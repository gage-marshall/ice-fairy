#!/usr/bin/env python3
"""
glTF -> TMD for the PlayStation shell's boot logo (disc sectors 5-11).

The shell's loader (scph5501 src/shell/intro.c, intro_unpack_model) is tiny, so the TMD is
written to exactly what it reads:
  - one object, primitives only of type 0x20 (flat triangle, lit, one normal), 16 bytes each
  - at most 600 faces (the shell's POLY3 poly[600]), whole TMD at most 7 sectors (14336 bytes)
  - one RGB per face, lit by the shell's fixed light matrix (top, +Z, -X) over a 100/255 ambient
  - back faces culled (RotAverageNclip3): faces must wind clockwise as seen by the camera
  - coordinates in PSX convention (Y down), fitted to the bounding box of Sony's logo so the
    shell's fixed camera (rot {0x104,-0x1E,0}, trans {0,-0x154,0x1700}, h=0x400) frames it the same

Textures are flattened: each triangle takes the most common opaque texel under it (alpha-masked
texels are ignored; a triangle with none is dropped). Blockbench-style models with palette
textures survive this well.

Usage: gltf2tmd.py model.gltf out.tmd [--preview out.png] [--max-faces 600] [--light-bias 0.35]
Needs numpy and Pillow (the system python3 has both).
"""
import argparse, base64, io, json, math, os, struct, sys
import numpy as np
from PIL import Image, ImageDraw

MAX_FACES = 600
MAX_BYTES = 7 * 2048
# Sony's logo bounding box (from the decompile's intro_logo_tmd.h): the fit target
LOGO_MIN = np.array([-611, -775, -943])
LOGO_MAX = np.array([608, 231, 594])


# ------------------------------------------------------------------------------------ glTF
def load_gltf(path):
    g = json.load(open(path))
    base = os.path.dirname(path)

    def blob(uri):
        if uri.startswith("data:"):
            return base64.b64decode(uri.split(",", 1)[1])
        return open(os.path.join(base, uri), "rb").read()

    bufs = [blob(b["uri"]) for b in g["buffers"]]

    def acc(i):
        a = g["accessors"][i]
        bv = g["bufferViews"][a["bufferView"]]
        n = {"SCALAR": 1, "VEC2": 2, "VEC3": 3, "VEC4": 4}[a["type"]]
        dt = {5126: np.float32, 5123: np.uint16, 5125: np.uint32, 5121: np.uint8}[a["componentType"]]
        off = bv.get("byteOffset", 0) + a.get("byteOffset", 0)
        stride = bv.get("byteStride")
        item = np.dtype(dt).itemsize * n
        raw = bufs[bv["buffer"]]
        if stride and stride != item:
            rows = [np.frombuffer(raw, dt, n, off + k * stride) for k in range(a["count"])]
            arr = np.array(rows)
        else:
            arr = np.frombuffer(raw, dt, a["count"] * n, off).reshape(a["count"], n)
        return arr if n > 1 else arr[:, 0]

    images = []
    for im in g.get("images", []):
        data = blob(im["uri"]) if "uri" in im else bufs[g["bufferViews"][im["bufferView"]]["buffer"]]
        images.append(np.array(Image.open(io.BytesIO(data)).convert("RGBA")))
    return g, acc, images


def node_matrix(n):
    if "matrix" in n:
        return np.array(n["matrix"], float).reshape(4, 4).T
    t = np.array(n.get("translation", [0, 0, 0]), float)
    x, y, z, w = n.get("rotation", [0, 0, 0, 1])
    s = np.array(n.get("scale", [1, 1, 1]), float)
    r = np.array([
        [1 - 2 * (y * y + z * z), 2 * (x * y - z * w), 2 * (x * z + y * w)],
        [2 * (x * y + z * w), 1 - 2 * (x * x + z * z), 2 * (y * z - x * w)],
        [2 * (x * z - y * w), 2 * (y * z + x * w), 1 - 2 * (x * x + y * y)]])
    m = np.eye(4)
    m[:3, :3] = r * s
    m[:3, 3] = t
    return m


def triangles(g, acc, images):
    """World-space triangles: list of (3x3 positions, rgb or None, name)."""
    out = []
    mats = g.get("materials", [])

    def tex_for(mi):
        if mi is None or mi >= len(mats):
            return None, (255, 255, 255), 0.5, False
        m = mats[mi]
        pbr = m.get("pbrMetallicRoughness", {})
        f = pbr.get("baseColorFactor", [1, 1, 1, 1])
        cut = m.get("alphaCutoff", 0.5) if m.get("alphaMode") == "MASK" else -1
        t = pbr.get("baseColorTexture")
        img = images[g["textures"][t["index"]]["source"]] if t else None
        return img, tuple(int(255 * c) for c in f[:3]), cut, m.get("doubleSided", False)

    def walk(ni, parent):
        n = g["nodes"][ni]
        m = parent @ node_matrix(n)
        if "mesh" in n:
            for p in g["meshes"][n["mesh"]]["primitives"]:
                if p.get("mode", 4) != 4:
                    continue
                pos = acc(p["attributes"]["POSITION"]).astype(float)
                pos = (m[:3, :3] @ pos.T).T + m[:3, 3]
                uv = acc(p["attributes"]["TEXCOORD_0"]) if "TEXCOORD_0" in p["attributes"] else None
                idx = acc(p["indices"]) if "indices" in p else np.arange(len(pos))
                img, factor, cut, double = tex_for(p.get("material"))
                if double:   # only open meshes (planes, shells) need their back side
                    key = [tuple(np.round(v, 4)) for v in pos]
                    ec = {}
                    for k in range(0, len(idx) - 2, 3):
                        t3 = [key[i] for i in idx[k:k + 3]]
                        for j in range(3):
                            e = tuple(sorted((t3[j], t3[(j + 1) % 3])))
                            ec[e] = ec.get(e, 0) + 1
                    double = any(c == 1 for c in ec.values())
                for k in range(0, len(idx) - 2, 3):
                    tri = idx[k:k + 3]
                    rgb = factor if img is None or uv is None else dominant(img, uv[tri], cut)
                    if rgb is not None:
                        out.append((pos[tri], rgb, n.get("name", "")))
                        if double:   # the back side too; the visibility pass drops it where hidden
                            out.append((pos[tri[::-1]], rgb, n.get("name", "")))
        for c in n.get("children", []):
            walk(c, m)

    for root in g["scenes"][g.get("scene", 0)]["nodes"]:
        walk(root, np.eye(4))
    return out


def dominant(img, uv, cut):
    """Most common opaque texel inside the UV triangle (None if all of it is cut out)."""
    h, w = img.shape[:2]
    p = np.array(uv, float) * [w, h]
    x0, y0 = np.floor(p.min(0)).astype(int)
    x1, y1 = np.ceil(p.max(0)).astype(int)
    x0, y0 = max(x0, 0), max(y0, 0)
    x1, y1 = min(max(x1, x0 + 1), w), min(max(y1, y0 + 1), h)
    ys, xs = np.mgrid[y0:y1, x0:x1]
    cx, cy = xs + 0.5, ys + 0.5
    a, b, c = p

    def edge(u, v):
        return (v[0] - u[0]) * (cy - u[1]) - (v[1] - u[1]) * (cx - u[0])

    e0, e1, e2 = edge(a, b), edge(b, c), edge(c, a)
    inside = ((e0 >= 0) & (e1 >= 0) & (e2 >= 0)) | ((e0 <= 0) & (e1 <= 0) & (e2 <= 0))
    px = img[y0:y1, x0:x1][inside]
    if len(px) == 0:   # degenerate in UV: sample the centroid
        cxy = np.clip(p.mean(0).astype(int), 0, [w - 1, h - 1])
        px = img[cxy[1], cxy[0]][None]
    if cut >= 0:
        px = px[px[:, 3] >= cut * 255]
        if len(px) == 0:
            return None
    cols, counts = np.unique(px[:, :3], axis=0, return_counts=True)
    return tuple(int(v) for v in cols[counts.argmax()])


# ------------------------------------------------------------------------------- reduction
def weld(tris, grid):
    """Shared vertex list on an integer grid; drops triangles that collapse."""
    verts, vmap, faces = [], {}, []
    for pos, rgb, name in tris:
        ids = []
        for v in pos:
            key = tuple(int(round(c)) for c in v / grid)
            if key not in vmap:
                vmap[key] = len(verts)
                verts.append(key)
            ids.append(vmap[key])
        if len(set(ids)) == 3:
            faces.append((ids, rgb, name))
    return np.array(verts, float) * grid, faces


def dedupe_faces(faces):
    """Drop exact duplicates and coincident back-to-back pairs that can never both show."""
    seen, out = set(), []
    for ids, rgb, name in faces:
        k = ids.index(min(ids))
        key = tuple(ids[k:] + ids[:k])          # same triangle, same winding
        if key in seen:
            continue
        seen.add(key)
        out.append((ids, rgb, name))
    return out


def area(V, ids):
    a, b, c = V[ids[0]], V[ids[1]], V[ids[2]]
    return 0.5 * np.linalg.norm(np.cross(b - a, c - a))


def merge_coplanar(V, faces):
    """Collapse pairs of triangles that form a flat same-colored quad split into more pieces
    than needed: repeatedly remove a vertex whose surrounding fan is planar and one color.
    Safe for box-modeled (Blockbench) geometry, which is what this is for."""
    faces = [list(f) for f in faces]
    changed = True
    while changed:
        changed = False
        fan = {}
        for fi, (ids, rgb, name) in enumerate(faces):
            for v in ids:
                fan.setdefault(v, []).append(fi)
        for v, fis in fan.items():
            if len(fis) < 3 or any(faces[fi] is None for fi in fis):
                continue
            if len({faces[fi][1] for fi in fis}) != 1:
                continue
            ns = [np.cross(V[faces[fi][0][1]] - V[faces[fi][0][0]], V[faces[fi][0][2]] - V[faces[fi][0][0]]) for fi in fis]
            ns = [n / (np.linalg.norm(n) or 1) for n in ns]
            if min(np.dot(ns[0], n) for n in ns) < 0.9999:
                continue
            # ordered boundary ring around v
            edges = {}
            for fi in fis:
                ids = faces[fi][0]
                k = ids.index(v)
                edges[ids[(k + 1) % 3]] = ids[(k + 2) % 3]
            if len(edges) != len(fis):
                continue
            start = next(iter(edges))
            ring, cur = [start], edges[start]
            while cur != start and cur in edges and len(ring) <= len(edges):
                ring.append(cur)
                cur = edges[cur]
            if cur != start or len(ring) != len(fis):
                continue      # v is on an open boundary
            # drop the ring points that are collinear (a boundary vertex in the middle of a
            # straight edge) and see if what is left is convex; then fan-triangulate it
            pts = ring
            keep = []
            for i in range(len(pts)):
                a, b, c = V[pts[i - 1]], V[pts[i]], V[pts[(i + 1) % len(pts)]]
                if np.linalg.norm(np.cross(b - a, c - b)) > 1e-6:
                    keep.append(pts[i])
            # collinear ring points are still used by neighbors: keep them unless unshared
            pts = ring
            n0 = ns[0]
            ok = True
            for i in range(len(pts)):
                a, b, c = V[pts[i - 1]], V[pts[i]], V[pts[(i + 1) % len(pts)]]
                if np.dot(np.cross(b - a, c - b), n0) < -1e-6:
                    ok = False
                    break
            if not ok:
                continue
            rgb, name = faces[fis[0]][1], faces[fis[0]][2]
            new = []
            for i in range(1, len(pts) - 1):
                tri = [pts[0], pts[i], pts[i + 1]]
                if area(V, tri) > 1e-9:
                    new.append([tri, rgb, name])
            if len(new) >= len(fis):
                continue
            for fi in fis:
                faces[fi] = None
            faces.extend(new)
            changed = True
            break
        faces = [f for f in faces if f is not None]
    return [tuple(f) for f in faces]


def visible_faces(P, faces):
    """Faces the shell's fixed camera can see: a face-ID z-buffer at 640x480 from the real view,
    keeping faces that win at least one pixel (sub-pixel faces count their centroid). Box models
    bury many faces (arms inside sleeves, legs under skirts), and the back is never seen."""
    sx, sy, sz = project(P)
    tris = [f[0] for f in faces]
    front = [k for k, t in enumerate(tris) if nclip(sx, sy, t) > 0]
    ib = raster(sx, sy, sz, tris, front, painter=False, subpixel=True)
    seen = np.zeros(len(faces), int)
    ids, counts = np.unique(ib[ib >= 0], return_counts=True)
    seen[ids] = counts
    return [f for k, f in enumerate(faces) if seen[k] > 0], seen


def decimate(V, faces, target):
    """Quadric edge collapse (Garland-Heckbert) down to `target` faces. Colour boundaries and
    open edges get stiff penalty planes, so outlines (eyes, ribbon, hem lines) hold while flat
    and gently curved runs merge. Collapses that flip a face or merge two colours' vertices
    across a boundary at no cost are rejected by the penalties and the flip test."""
    V = V.copy()
    faces = [[list(f[0]), f[1], f[2]] for f in faces]
    alive = [True] * len(faces)

    def plane(ids):
        a, b, c = V[ids[0]], V[ids[1]], V[ids[2]]
        n = np.cross(b - a, c - a)
        l = np.linalg.norm(n)
        if l == 0:
            return None, 0
        n /= l
        return np.append(n, -np.dot(n, a)), l / 2

    Q = np.zeros((len(V), 4, 4))
    edge_faces = {}
    for fi, (ids, rgb, _) in enumerate(faces):
        p, ar = plane(ids)
        if p is None:
            continue
        K = np.outer(p, p) * ar
        for v in ids:
            Q[v] += K
        for k in range(3):
            e = tuple(sorted((ids[k], ids[(k + 1) % 3])))
            edge_faces.setdefault(e, []).append(fi)
    scale = np.ptp(V, axis=0).max()
    for e, fis in edge_faces.items():
        cols = {faces[fi][1] for fi in fis}
        rim = False
        if len(fis) == 2:
            pa, _ = plane(faces[fis[0]][0])
            pb, _ = plane(faces[fis[1]][0])
            rim = pa is not None and pb is not None and np.dot(pa[:3], pb[:3]) < -0.95
        if len(fis) == 1 or len(cols) > 1 or rim:
            fi = fis[0]
            p, _ = plane(faces[fi][0])
            if p is None:
                continue
            a, b = V[e[0]], V[e[1]]
            n = np.cross(b - a, p[:3])
            l = np.linalg.norm(n)
            if l == 0:
                continue
            n /= l
            pp = np.append(n, -np.dot(n, a))
            K = np.outer(pp, pp) * scale * scale * 50
            Q[e[0]] += K
            Q[e[1]] += K

    vf = {}
    for fi, f in enumerate(faces):
        for v in f[0]:
            vf.setdefault(v, set()).add(fi)

    def cost(a, b):
        q = Q[a] + Q[b]
        best = None
        for p in (V[a], V[b], (V[a] + V[b]) / 2):
            h = np.append(p, 1)
            c = h @ q @ h
            if best is None or c < best[0]:
                best = (c, p)
        return best

    n_alive = sum(alive)
    while n_alive > target:
        edges = set()
        for fi, f in enumerate(faces):
            if alive[fi]:
                ids = f[0]
                for k in range(3):
                    edges.add(tuple(sorted((ids[k], ids[(k + 1) % 3]))))
        cand = sorted((cost(a, b)[0], a, b) for a, b in edges)
        done = False
        for c, a, b in cand:
            _, p = cost(a, b)
            # reject collapses that flip a surviving face
            ok = True
            for fi in (vf[a] | vf[b]):
                if not alive[fi]:
                    continue
                ids = faces[fi][0]
                if a in ids and b in ids:
                    continue
                old = np.cross(V[ids[1]] - V[ids[0]], V[ids[2]] - V[ids[0]])
                new_pts = [p if v in (a, b) else V[v] for v in ids]
                new = np.cross(new_pts[1] - new_pts[0], new_pts[2] - new_pts[0])
                if np.dot(old, new) <= 0:
                    ok = False
                    break
            if not ok:
                continue
            V[a] = p
            Q[a] = Q[a] + Q[b]
            for fi in list(vf[b]):
                if not alive[fi]:
                    continue
                ids = faces[fi][0]
                if a in ids:
                    alive[fi] = False
                    n_alive -= 1
                    for v in ids:
                        vf[v].discard(fi)
                else:
                    ids[ids.index(b)] = a
                    vf[a].add(fi)
            vf[b] = set()
            done = True
            break
        if not done:
            break
    return V, [tuple(f) for fi, f in enumerate(faces) if alive[fi]]


def drop_smallest(V, faces, limit):
    if len(faces) <= limit:
        return faces
    order = sorted(range(len(faces)), key=lambda i: area(V, faces[i][0]))
    gone = set(order[:len(faces) - limit])
    return [f for i, f in enumerate(faces) if i not in gone]


# ------------------------------------------------------------------------------------- TMD
def build_tmd(V, faces, light_bias, normal_tol=4.0, gain=1.0, V_out=None):
    """V in PSX units (Y down), the shape the normals come from; V_out the vertex positions
    written (the orthographic pre-warp of --iso; default V). Returns (bytes, verts, normals,
    prims). Primitives keep the order of `faces`."""
    V_out = V if V_out is None else V_out
    vi = sorted({i for f in faces for i in f[0]})
    remap = {old: new for new, old in enumerate(vi)}
    verts = np.round(V_out[vi]).astype(int)
    normals, nmap, prims = [], {}, []
    bias = np.array(light_bias, float)
    normal_cos = math.cos(math.radians(normal_tol))
    for ids, rgb, _ in faces:
        a, b, c = (V[i] for i in ids)
        n = np.cross(b - a, c - a)
        n = n / (np.linalg.norm(n) or 1)
        n = n + bias
        n = n / (np.linalg.norm(n) or 1)
        # flat shading through a 40% ambient hides small differences: share normals within
        # normal_tol, which keeps the normal table (8 bytes each) from eating the budget
        best = -1
        for k, m in enumerate(normals):
            if np.dot(n, np.array(m) / 4096) > normal_cos:
                best = k
                break
        if best < 0:
            best = len(normals)
            normals.append(tuple(int(round(x * 4096)) for x in n))
        prims.append((best, [remap[i] for i in ids], tuple(min(255, int(round(c * gain))) for c in rgb)))
    prim_top = 28
    vert_top = prim_top + 16 * len(prims)
    norm_top = vert_top + 8 * len(verts)
    out = bytearray(struct.pack("<3I", 0x41, 0, 1))
    out += struct.pack("<7I", vert_top, len(verts), norm_top, len(normals), prim_top, len(prims), 0)
    for ni, (v0, v1, v2), (r, g, b) in prims:
        out += struct.pack("<I", 0x20000304)          # mode 0x20 (F3, lit), ilen 3, olen 4
        out += struct.pack("<4B", *(min(255, int(round(c * gain))) for c in (r, g, b)), 0x20)
        out += struct.pack("<2H", ni, v0)             # norm0 | vert0 << 16
        out += struct.pack("<2H", v1, v2)             # vert1 | vert2 << 16
    for x, y, z in verts:
        out += struct.pack("<4h", x, y, z, 0)
    for x, y, z in normals:
        out += struct.pack("<4h", x, y, z, 0)
    return bytes(out), verts, normals, prims


# ------------------------------------------------------------------------------ preview
def rot_matrix(rx, ry, rz):
    """libgte RotMatrix (angles in 4096 = 360 deg): M = Rx * Ry * Rz."""
    ax, ay, az = (a * 2 * math.pi / 4096 for a in (rx, ry, rz))
    cx, sx, cy, sy, cz, sz = math.cos(ax), math.sin(ax), math.cos(ay), math.sin(ay), math.cos(az), math.sin(az)
    Rx = np.array([[1, 0, 0], [0, cx, -sx], [0, sx, cx]])
    Ry = np.array([[cy, 0, sy], [0, 1, 0], [-sy, 0, cy]])
    Rz = np.array([[cz, -sz, 0], [sz, cz, 0], [0, 0, 1]])
    return Rx @ Ry @ Rz


# ------------------------------------------------------------------- the shell's camera and GPU
# Every shell this targets (v2.x-v4.x) draws the logo from one fixed camera for the whole scene:
# intro_rotation {0x104, -0x1E, 0}, intro_translation {0, -0x154, 0x1700} (the BIOS image at
# 0x600C4; the fly-in of intro_camera_step is v1.x only). H = 0x400, offset (0x140, 0xF0).
CAM_ROT = (0x104, -0x1E, 0)
CAM_T = np.array([0, -0x154, 0x1700], float)
CAM_H = 0x400
SCREEN_W, SCREEN_H = 640, 480
LIGHT = np.array([[0, 0, 0xFA0], [0, -0xFA0, 0], [-0xFA0, 0, 0]]) / 4096
COLOR = np.array([[0xFA0, 0xBB8, 0xFA0]] * 3) / 4096
BACK = np.array([100, 100, 100]) / 255


def to_view(P):
    return P @ rot_matrix(*CAM_ROT).T + CAM_T


def from_view(W):
    return (W - CAM_T) @ rot_matrix(*CAM_ROT)


def project(P):
    """GTE RTPS: screen x, y and the integer SZ."""
    v = to_view(P)
    z = np.maximum(np.trunc(v[:, 2]), 1)
    return 320 + v[:, 0] * CAM_H / z, 240 + v[:, 1] * CAM_H / z, z


def nclip(sx, sy, t):
    a, b, c = t
    return (sx[b] - sx[a]) * (sy[c] - sy[a]) - (sy[b] - sy[a]) * (sx[c] - sx[a])


def shell_order(sx, sy, sz, tris):
    """What the shell draws, in GPU order. RotAverageNclip3 + AVSZ3 (ZSF3 = 0x155), then
    otz >>= 2 into a 0x400-entry reverse ordering table: front faces with 0 < otz < 0x400 only.
    DrawOTag walks from the far end; AddPrim pushes onto a bucket's head, so within a bucket
    the face later in the TMD is drawn first and the earlier one ends on top."""
    keep = []
    for k, t in enumerate(tris):
        otz = ((0x155 * int(sz[t[0]] + sz[t[1]] + sz[t[2]])) >> 12) >> 2
        if nclip(sx, sy, t) > 0 and 0 < otz < 0x400:
            keep.append((otz, k))
    return [k for otz, k in sorted(keep, key=lambda e: (-e[0], -e[1]))]


def raster(sx, sy, sz, tris, order, painter, subpixel=False):
    """640x480 face-ID buffer. painter: the last face drawn wins (the GPU); otherwise the
    nearest wins (screen-interpolated 1/z), the picture the model should make."""
    ib = np.full((SCREEN_H, SCREEN_W), -1)
    zb = np.zeros((SCREEN_H, SCREEN_W))
    for k in order:
        a, b, c = tris[k]
        x = np.array([sx[a], sx[b], sx[c]]); y = np.array([sy[a], sy[b], sy[c]])
        cross = (x[1] - x[0]) * (y[2] - y[0]) - (y[1] - y[0]) * (x[2] - x[0])
        if cross <= 0:
            continue
        x0, x1 = max(int(x.min()), 0), min(int(np.ceil(x.max())) + 1, SCREEN_W)
        y0, y1 = max(int(y.min()), 0), min(int(np.ceil(y.max())) + 1, SCREEN_H)
        if x0 >= x1 or y0 >= y1:
            continue
        gy, gx = np.mgrid[y0:y1, x0:x1] + 0.5
        w0 = (x[2] - x[1]) * (gy - y[1]) - (y[2] - y[1]) * (gx - x[1])
        w1 = (x[0] - x[2]) * (gy - y[2]) - (y[0] - y[2]) * (gx - x[2])
        w2 = cross - w0 - w1
        m = (w0 >= 0) & (w1 >= 0) & (w2 >= 0)
        if subpixel and not m.any():
            cy_, cx_ = int(y.mean()), int(x.mean())
            if y0 <= cy_ < y1 and x0 <= cx_ < x1:
                m[cy_ - y0, cx_ - x0] = True
        if not m.any():
            continue
        region = ib[y0:y1, x0:x1]
        if painter:
            region[m] = k
        else:
            iz = (w0 / sz[a] + w1 / sz[b] + w2 / sz[c]) / cross
            zr = zb[y0:y1, x0:x1]
            win = m & (iz > zr)
            zr[win] = iz[win]
            region[win] = k
    return ib


def lit(rgb, n):
    """NormalColorDpq without the fog: ambient + colour matrix x clamp(light matrix x n)."""
    k = BACK + COLOR @ np.maximum(0, LIGHT @ n)
    return tuple(int(min(255, c * f)) for c, f in zip(rgb, k))


def face_colors(verts, normals, prims):
    return [lit(rgb, np.array(normals[ni]) / 4096) for ni, ids, rgb in prims]


def depth_sort(P, faces):
    """Nearest first: the shell puts the earlier face on top inside an ordering-table bucket."""
    z = to_view(P)[:, 2]
    return sorted(faces, key=lambda f: sum(z[i] for i in f[0]))


def painter_errors(P, tris, colors, min_px=3):
    """Face pairs the ordering table draws in the wrong order: (drawn on top, should be on
    top) -> wrong pixels, counting only pairs whose lit colours differ."""
    from collections import Counter
    sx, sy, sz = project(P)
    order = shell_order(sx, sy, sz, tris)
    pb = raster(sx, sy, sz, tris, order, painter=True)
    zb = raster(sx, sy, sz, tris, order, painter=False)
    bad = (pb != zb) & (pb >= 0) & (zb >= 0)
    pairs = Counter(zip(pb[bad].tolist(), zb[bad].tolist()))
    return {p: n for p, n in pairs.items() if n >= min_px and colors[p[0]] != colors[p[1]]}


def occlusions(P, tris, colors, min_px=1):
    """(front, back) -> pixels, for every pair of drawn faces that overlap on screen with the
    front one visible there: the front face has to be drawn after the back one. Pairs of the
    same lit colour are left out (either order looks the same)."""
    from collections import Counter
    sx, sy, sz = project(P)
    drawn = shell_order(sx, sy, sz, tris)
    win = raster(sx, sy, sz, tris, drawn, painter=False)
    pairs = Counter()
    for k in drawn:
        solo = raster(sx, sy, sz, tris, [k], painter=True)   # k's own coverage
        under = win[solo == k]
        for w, n in zip(*np.unique(under[(under >= 0) & (under != k)], return_counts=True)):
            if colors[w] != colors[k]:
                pairs[(int(w), k)] += int(n)
    return {p: n for p, n in pairs.items() if n >= min_px}


def solve_depths(P, tris, pairs, margin=8, limit=600, rounds=400):
    """Slide vertices along their view rays (which leaves the picture unchanged) so every
    front face's summed SZ is below its back face's by `margin`: then the ordering table puts
    it in a nearer bucket, or in the same bucket earlier in the TMD (faces are written sorted
    by summed SZ), and the GPU draws it last. Returns the moved positions."""
    v = to_view(P)
    z = v[:, 2].copy()
    d = np.zeros(len(P))
    cons = [(tris[f], tris[b]) for f, b in pairs]
    for _ in range(rounds):
        worst = 0
        for tf, tb in cons:
            only_f = [i for i in tf if i not in tb]
            only_b = [i for i in tb if i not in tf]
            if not only_f and not only_b:
                continue
            viol = sum(z[i] + d[i] for i in tf) + margin - sum(z[i] + d[i] for i in tb)
            if viol > 0:
                worst = max(worst, viol)
                step = viol / (len(only_f) + len(only_b)) + 0.01
                for i in only_f:
                    d[i] -= step
                for i in only_b:
                    d[i] += step
        np.clip(d, -limit, limit, out=d)
        if worst == 0:
            break
    return from_view(v * ((z + d) / z)[:, None])


def split_longest(V, faces, fi, warp):
    """Split face fi's longest on-screen edge at its midpoint, and the neighbour across it
    (no T-junction). The midpoint is taken in the unwarped shape, which the orthographic
    pre-warp maps onto the edge's screen midpoint."""
    ids = faces[fi][0]
    sx, sy, _ = project(warp(V[list(ids)]))
    e = max(range(3), key=lambda k: (sx[k] - sx[(k + 1) % 3]) ** 2 + (sy[k] - sy[(k + 1) % 3]) ** 2)
    i, j = ids[e], ids[(e + 1) % 3]
    V = np.vstack([V, (V[i] + V[j]) / 2])
    m = len(V) - 1
    out = []
    for f in faces:
        t = list(f[0])
        if i in t and j in t:
            r = [v for v in t if v not in (i, j)][0]
            k = t.index(r)
            p, q = t[(k + 1) % 3], t[(k + 2) % 3]        # winding r -> p -> q
            out.append(([r, p, m], f[1], f[2]))
            out.append(([r, m, q], f[1], f[2]))
        else:
            out.append(f)
    return V, out


def iso_fit(V, yaw, pitch, ortho):
    """Turn the model so the shell's fixed camera sees it isometrically (yaw, then pitch looking
    down), framed where the upright model was. With ortho, pre-warp it as well: scaling view x
    and y by z/z0 cancels the GTE's perspective divide, so the shell renders a true orthographic
    projection while depth (ordering, fog) is unchanged. Returns (shape, warp)."""
    sx, sy, _ = project(V)
    c = (V.min(0) + V.max(0)) / 2
    z0 = to_view(c[None])[0, 2]
    u = (V - c) @ rot_matrix(pitch * 4096 / 360, yaw * 4096 / 360, 0).T
    s = (sy.max() - sy.min()) * z0 / (CAM_H * np.ptp(u[:, 1]))
    w = u * s
    w[:, 0] += ((sx.min() + sx.max()) / 2 - 320) * z0 / CAM_H - (w[:, 0].min() + w[:, 0].max()) / 2
    w[:, 1] += ((sy.min() + sy.max()) / 2 - 240) * z0 / CAM_H - (w[:, 1].min() + w[:, 1].max()) / 2
    w[:, 2] += z0

    def warp(X):
        if not ortho:
            return X
        v = to_view(X)
        v[:, :2] *= v[:, 2:3] / z0
        return from_view(v)
    return from_view(w), warp


def preview(path, verts, normals, prims):
    """The shell's final frame (fog fully in): its camera, lights, back-face culling, ordering
    table and draw order, rasterised at 640x480."""
    P = verts.astype(float)
    sx, sy, sz = project(P)
    tris = [ids for ni, ids, rgb in prims]
    ib = raster(sx, sy, sz, tris, shell_order(sx, sy, sz, tris), painter=True)
    pal = np.array(face_colors(verts, normals, prims) + [(0, 0, 0)], np.uint8)
    Image.fromarray(pal[ib]).save(path)


# ------------------------------------------------------------------------------------ main
def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("gltf")
    ap.add_argument("out")
    ap.add_argument("--preview")
    ap.add_argument("--max-faces", type=int, default=MAX_FACES)
    ap.add_argument("--gain", type=float, default=0.8,
                    help="colour scale: the shell adds three lights to a 40%% ambient, so source "
                         "colours saturate unless darkened (Sony's logo colours are authored dark)")
    ap.add_argument("--light-bias", default="-0.1,-0.3,0.3",
                    help="added to each face normal before normalising (x,y,z, PSX axes): "
                         "the shell lights from above, +Z and -X; the camera looks from -Z")
    ap.add_argument("--yaw", type=float, default=0, help="turn the model (degrees) before fitting")
    ap.add_argument("--height", type=float, default=0, help="model height in PSX units (default: the logo's)")
    ap.add_argument("--iso", action="store_true",
                    help="isometric view: turn the model and pre-warp it so the shell renders an "
                         "orthographic projection")
    ap.add_argument("--iso-yaw", type=float, default=-45,
                    help="degrees; -45 turns the front toward screen right, where it lights best")
    ap.add_argument("--iso-pitch", type=float, default=math.degrees(math.atan(1 / math.sqrt(2))),
                    help="degrees looking down (true isometric: 35.264)")
    ap.add_argument("--perspective", action="store_true", help="with --iso: keep the shell's perspective")
    ap.add_argument("--split-reserve", type=int, default=1600,
                    help="bytes kept free after simplifying for splits that fix ordering errors")
    args = ap.parse_args()

    g, acc, images = load_gltf(args.gltf)
    tris = triangles(g, acc, images)
    n_src = len(tris)

    # glTF (Y up, -Z forward) -> PSX (Y down); the shell's camera looks from -Z toward +Z, so a
    # model facing +Z in glTF (front toward the viewer in most tools) must face -Z here: flip Y
    # and Z, i.e. rotate 180 deg about X. Then an optional yaw.
    yaw = math.radians(args.yaw)
    Ry = np.array([[math.cos(yaw), 0, math.sin(yaw)], [0, 1, 0], [-math.sin(yaw), 0, math.cos(yaw)]])
    F = np.diag([1, -1, -1]) @ Ry
    all_pos = np.concatenate([t[0] for t in tris])
    lo, hi = all_pos.min(0), all_pos.max(0)
    height = args.height or (LOGO_MAX[1] - LOGO_MIN[1]) * 1.1
    scale = height / (hi[1] - lo[1])
    centre = (lo + hi) / 2
    feet = LOGO_MAX[1]                       # stand where the logo's base is
    out_tris = []
    for pos, rgb, name in tris:
        p = ((pos - centre) * scale) @ F.T
        p[:, 1] += feet - (hi[1] - centre[1]) * scale
        p[:, 2] += (LOGO_MIN[2] + LOGO_MAX[2]) / 2
        # F has det +1 (two flips, one rotation), so the winding is unchanged; glTF is CCW-front
        # seen from outside, the GTE's NCLIP wants CW on screen with Y down: same handedness flip
        # cancels, so keep the order
        out_tris.append((p, rgb, name))

    V, faces = weld(out_tris, grid=1.0)
    n_weld = len(faces)
    faces = dedupe_faces(faces)
    n_dedupe = len(faces)
    faces = merge_coplanar(V, faces)
    n_merge = len(faces)
    warp = lambda X: X
    if args.iso:
        V, warp = iso_fit(V, args.iso_yaw, args.iso_pitch, ortho=not args.perspective)
    faces, _ = visible_faces(warp(V), faces)
    n_vis = len(faces)
    bias = [float(x) for x in args.light_bias.split(",")]

    def shape_colors(V, faces):
        out = []
        for ids, rgb, _ in faces:
            n = np.cross(V[ids[1]] - V[ids[0]], V[ids[2]] - V[ids[0]])
            n = n / (np.linalg.norm(n) or 1) + bias
            out.append(lit(tuple(min(255, int(round(c * args.gain))) for c in rgb), n / np.linalg.norm(n)))
        return out

    def build(V, faces, order_fix=False):
        out = warp(V)
        if order_fix:
            tris = [f[0] for f in faces]
            out = solve_depths(out, tris, occlusions(out, tris, shape_colors(V, faces)))
        faces = depth_sort(out, faces)
        return (faces,) + build_tmd(V, faces, bias, gain=args.gain, V_out=out)

    # simplify until the face and byte limits hold with room left for splits
    budget = MAX_BYTES - args.split_reserve
    face_cap = args.max_faces - args.split_reserve // 40 * 2
    target = min(face_cap, len(faces))
    while True:
        V2, f2 = decimate(V, faces, target) if target < len(faces) else (V, faces)
        f2, tmd, verts, normals, prims = build(V2, f2)
        if len(tmd) <= budget or target < 64:
            break
        target -= max(8, (len(tmd) - budget) // 40)
    n_dec = len(prims)

    # fix the ordering table's mistakes: depths first; where faces interpenetrate or overlap
    # cyclically no depths work, so split the bigger face of the worst remaining pair
    splits = 0
    f2, tmd, verts, normals, prims = build(V2, f2, order_fix=True)
    while True:
        errs = painter_errors(verts.astype(float), [ids for _, ids, _ in prims],
                              face_colors(verts, normals, prims))
        if not errs:
            break
        sx, sy, _ = project(verts.astype(float))
        done = False
        for (top, under), n in sorted(errs.items(), key=lambda e: -e[1])[:4]:
            big = max((top, under), key=lambda k: abs(nclip(sx, sy, prims[k][1])))
            V3, f3 = split_longest(V2, f2, big, warp)       # f2 is in prims order
            f3, tmd3, verts3, normals3, prims3 = build(V3, f3, order_fix=True)
            if len(tmd3) <= MAX_BYTES and len(prims3) <= args.max_faces:
                V2, f2, tmd, verts, normals, prims = V3, f3, tmd3, verts3, normals3, prims3
                splits += 1
                done = True
                break
        if not done:
            break
    left = sum(painter_errors(verts.astype(float), [ids for _, ids, _ in prims],
                              face_colors(verts, normals, prims)).values())
    print(f"triangles: {n_src} source, {n_weld} welded, {n_dedupe} deduped, {n_merge} merged, "
          f"{n_vis} visible, {n_dec} simplified, {len(prims)} after {splits} ordering splits")
    print(f"ordering errors left: {left} px")
    print(f"TMD: {len(verts)} vertices, {len(normals)} normals, {len(prims)} faces, "
          f"{len(tmd)} bytes (limit {MAX_BYTES}), colors {len({p[2] for p in prims})}")
    print(f"bounds: {verts.min(0)} .. {verts.max(0)}")
    from collections import Counter
    print("parts:", dict(Counter(f[2] for f in f2)))
    if len(prims) > MAX_FACES or len(tmd) > MAX_BYTES:
        sys.exit("over the shell's limits")
    if np.abs(verts).max() > 32767:
        sys.exit("coordinates overflow int16")
    with open(args.out, "wb") as f:
        f.write(tmd)
    if args.preview:
        preview(args.preview, verts, normals, prims)
        print("preview:", args.preview)


if __name__ == "__main__":
    main()
