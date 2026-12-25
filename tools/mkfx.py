#!/usr/bin/env python3
"""Assets for Ice Knot (psx/fx) -> a C header (psx/build.sh: build/psx/gen/fx_data.h).

  - three torus knots as tubes: SEG rings of SIDES vertices each, the same topology for all three, so one
    index list serves them. Vertices as the GTE loads them (VXY = y << 16 | x, VZ), normals the same way
    at 1.0 = 0x1000 (what NCCT wants).
  - sin1k: a 1024-step sine table, 1.0 = 0x1000.
  - two instruments, synthesized and encoded as SPU ADPCM (tools/mkfrogs.py's encoder): a bell for the
    arpeggio and a plucked bass, at 22050 Hz.
  - the song: 64 sixteenth-note steps, each a lead and a bass note as SPU pitch values (0 = rest).

usage: mkfx.py out.h [--wav dir]
"""
import math, os, struct, sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from mkfrogs import adpcm                       # noqa: E402

SEG, SIDES = 96, 8
KNOTS = [(2, 3), (3, 5), (2, 5)]                # (p, q): trefoil, then two busier ones
SCALE = 330.0                                   # curve units -> GTE units
TUBE = 0.36
RATE = 22050


def knot_curve(p, q, t):
    r = math.cos(q * t) + 2.0
    return (r * math.cos(p * t), r * math.sin(p * t), -math.sin(q * t))


def sub(a, b): return (a[0] - b[0], a[1] - b[1], a[2] - b[2])
def cross(a, b): return (a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0])
def dot(a, b): return a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
def norm(a):
    n = math.sqrt(dot(a, a)) or 1.0
    return (a[0] / n, a[1] / n, a[2] / n)


def knot_mesh(p, q):
    """Vertices and outward normals of a tube around the (p, q) torus knot, framed by parallel transport
    (no twisting), with the leftover twist at the seam spread along the tube so it closes."""
    ts = [2 * math.pi * i / SEG for i in range(SEG)]
    pts = [knot_curve(p, q, t) for t in ts]
    tan = [norm(sub(pts[(i + 1) % SEG], pts[i - 1])) for i in range(SEG)]
    # parallel transport a normal around the loop
    n0 = norm(cross(tan[0], (0.0, 0.0, 1.0)))
    frames = [n0]
    for i in range(1, SEG + 1):
        t = tan[i % SEG]
        n = frames[-1]
        n = norm(sub(n, tuple(dot(n, t) * c for c in t)))
        frames.append(n)
    # the twist left at the seam: angle between the transported and the starting normal
    nend, t0 = frames[SEG], tan[0]
    b0 = cross(t0, n0)
    twist = math.atan2(dot(nend, b0), dot(nend, n0))
    verts, norms = [], []
    for i in range(SEG):
        t = tan[i]
        n = frames[i]
        b = cross(t, n)
        a_off = -twist * i / SEG
        for k in range(SIDES):
            a = 2 * math.pi * k / SIDES + a_off
            d = tuple(math.cos(a) * n[j] + math.sin(a) * b[j] for j in range(3))
            v = tuple(pts[i][j] + TUBE * d[j] for j in range(3))
            verts.append(tuple(int(round(c * SCALE)) for c in v))
            norms.append(tuple(int(round(c * 4096 * 0.98)) for c in d))
    return verts, norms


def tris():
    """Two triangles per quad, wound so the outside faces the camera clockwise on screen (positive NCLIP
    after the GTE's projection, y down)."""
    out = []
    for i in range(SEG):
        for k in range(SIDES):
            a = i * SIDES + k
            b = i * SIDES + (k + 1) % SIDES
            c = ((i + 1) % SEG) * SIDES + k
            d = ((i + 1) % SEG) * SIDES + (k + 1) % SIDES
            out += [(a, b, c), (b, d, c)]
    return out


def check_winding(verts, norms, tl):
    """Every triangle's geometric normal should agree with its vertex normals (outward)."""
    bad = 0
    for a, b, c in tl:
        g = cross(sub(verts[b], verts[a]), sub(verts[c], verts[a]))
        n = tuple(norms[a][j] + norms[b][j] + norms[c][j] for j in range(3))
        bad += dot(g, n) < 0
    return bad


# ---------------------------------------------------------------------------------------- sound

def bell(f, dur=1.1):
    """An icy bell: inharmonic partials with their own decays, a soft click of an attack."""
    parts = [(1.0, 1.0, 0.45), (2.76, 0.45, 0.22), (5.40, 0.25, 0.12), (8.93, 0.12, 0.07), (2.0, 0.3, 0.35)]
    n = int(RATE * dur)
    out = []
    for i in range(n):
        t = i / RATE
        s = sum(a * math.sin(2 * math.pi * f * m * t) * math.exp(-t / d) for m, a, d in parts)
        out.append(s * min(1.0, t / 0.004))
    return out


def bass(f, dur=0.55):
    """A plucked bass: a sawtooth through a closing low-pass, decaying."""
    n = int(RATE * dur)
    out, y = [], 0.0
    for i in range(n):
        t = i / RATE
        saw = 2.0 * ((f * t) % 1.0) - 1.0
        cut = 0.02 + 0.35 * math.exp(-t / 0.06)
        y += (saw - y) * cut
        out.append(y * math.exp(-t / 0.25) * min(1.0, t / 0.003))
    return out


def normalize(s, peak=0.9):
    m = max(abs(v) for v in s) or 1.0
    return [v * peak / m for v in s]


BELL_HZ, BASS_HZ = 440.0, 110.0                 # the samples' own notes: A4 and A2
A4, A2 = 69, 45


def pitch(note, base_note):
    """SPU pitch (0x1000 = 44.1 kHz) to play a 22050 Hz sample of base_note as note."""
    return min(0x3FFF, round(RATE / 44100 * 4096 * 2 ** ((note - base_note) / 12)))


def song():
    """64 sixteenths: Am - F - C - G, a rising-and-falling arpeggio over a root/octave bass."""
    chords = [(57, [69, 72, 76, 81]), (53, [69, 72, 77, 81]), (48, [67, 72, 76, 79]), (55, [67, 71, 74, 79])]
    shape = [0, 1, 2, 3, 2, 1, 2, 3, 0, 1, 2, 3, 3, 2, 1, 2]
    lead, low = [], []
    for root, notes in chords:
        for s in range(16):
            lead.append(pitch(notes[shape[s]] + (12 if s in (6, 7, 14) else 0), A4))
            if s % 4 == 0:
                low.append(pitch(root - 12 + (12 if s == 8 else 0), A2))
            elif s in (6, 14):
                low.append(pitch(root - 12 + 7, A2))
            else:
                low.append(0)
    return lead, low


def words(blob):
    blob = bytes(blob) + bytes(-len(blob) % 4)
    return struct.unpack(f"<{len(blob) // 4}I", blob)


def emit(f, ctype, name, vals, per=8, fmt="{}"):
    f.write(f"static {ctype} {name}[{len(vals)}] = {{\n")
    for i in range(0, len(vals), per):
        f.write("    " + ", ".join(fmt.format(v) for v in vals[i:i + per]) + ",\n")
    f.write("};\n")


def main():
    out = sys.argv[1]
    tl = tris()
    meshes = [knot_mesh(p, q) for p, q in KNOTS]
    for (p, q), (v, n) in zip(KNOTS, meshes):
        bad = check_winding(v, n, tl)
        assert bad == 0, f"knot {p},{q}: {bad} triangles wound inward"
        assert max(abs(c) for xyz in v for c in xyz) < 0x7FFF
    sb = adpcm(normalize(bell(BELL_HZ)))
    bb = adpcm(normalize(bass(BASS_HZ)))
    lead, low = song()
    if "--wav" in sys.argv:
        import wave
        d = sys.argv[sys.argv.index("--wav") + 1]
        os.makedirs(d, exist_ok=True)
        for name, s in (("bell", bell(BELL_HZ)), ("bass", bass(BASS_HZ))):
            with wave.open(os.path.join(d, name + ".wav"), "wb") as w:
                w.setnchannels(1); w.setsampwidth(2); w.setframerate(RATE)
                w.writeframes(b"".join(struct.pack("<h", int(v * 30000)) for v in normalize(s)))
    with open(out, "w") as f:
        f.write("/* Generated by tools/mkfx.py: do not edit. */\n")
        f.write(f"#define N_KNOTS {len(KNOTS)}\n#define N_VERTS {SEG * SIDES}\n#define N_TRIS {len(tl)}\n")
        f.write(f"#define N_STEPS {len(lead)}\n")
        f.write("static char *knot_name[N_KNOTS] = { " +
                ", ".join(f'"{p},{q} TORUS KNOT"' for p, q in KNOTS) + " };\n")
        for i, (v, n) in enumerate(meshes):
            emit(f, "u32", f"knot{i}_v", [w for x, y, z in v for w in ((y & 0xFFFF) << 16 | (x & 0xFFFF), z & 0xFFFFFFFF)],
                 fmt="0x{:08X}")
            emit(f, "u32", f"knot{i}_n", [w for x, y, z in n for w in ((y & 0xFFFF) << 16 | (x & 0xFFFF), z & 0xFFFFFFFF)],
                 fmt="0x{:08X}")
        f.write("static u32 *knot_v[N_KNOTS] = { " + ", ".join(f"knot{i}_v" for i in range(len(KNOTS))) + " };\n")
        f.write("static u32 *knot_n[N_KNOTS] = { " + ", ".join(f"knot{i}_n" for i in range(len(KNOTS))) + " };\n")
        emit(f, "unsigned short", "tri_idx", [i for t in tl for i in t], per=12)
        emit(f, "short", "sin1k", [round(4096 * math.sin(2 * math.pi * i / 1024)) for i in range(1024)], per=16)
        f.write(f"#define BELL_BYTES {len(sb)}\n#define BASS_BYTES {len(bb)}\n")
        emit(f, "u32", "bell_adpcm", words(sb), fmt="0x{:08X}")
        emit(f, "u32", "bass_adpcm", words(bb), fmt="0x{:08X}")
        emit(f, "unsigned short", "song_lead", lead, per=16, fmt="0x{:04X}")
        emit(f, "unsigned short", "song_bass", low, per=16, fmt="0x{:04X}")
    print(f"{out}: {len(KNOTS)} knots x {SEG * SIDES} vertices / {len(tl)} triangles, "
          f"bell {len(sb)} B, bass {len(bb)} B, {len(lead)} steps")


if __name__ == "__main__":
    main()
