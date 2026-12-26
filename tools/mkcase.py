#!/usr/bin/env python3
"""Ice Fairy enclosure for the rev A board: a shell and a thin console-side plate, as STEP (and STL).

Run with the CAD venv (build123d on OpenCASCADE):
  .venv-cad/bin/python tools/mkcase.py [outdir]          (default: build/case)

Frame: the board seen from its outward side (module side, B.Cu). x runs from the board's USB end
(KiCad x = 128.5) toward the far end, y up (KiCad y = 107 is y = 0), z outward. The console-side face
of the board (F.Cu, with J1) is z = 0. KiCad looks at the board from the console side, so mapping it
here means mirroring x as well as y: (kx, ky, kz) -> (128.5 - kx, 107 - ky, kz) is a rotation, not a
reflection.

Parts:
  shell  - side walls and the back, open toward the console. The board drops in from the console side
           and rests on ledges along three edges; nothing touches the module end, which overhangs the
           edge. The USB end wall has a large rounded opening so thick cable overmolds still seat.
           The back carries the branding (engraved, so it prints face-down on the bed), a TOP arrow
           (the PSX connector is unkeyed) and a window over the module's buttons.
  plate  - the thin wall facing the console. It snaps in behind ridges at the shell's rim and clamps
           the board against the ledges. It covers the board from J1 up: below J1 there are only 3 mm
           of bare board, and a strip there would be a flimsy 56 mm cantilever (the connector body
           comes within 1.2 mm of the board edge at the USB end, so the strip can't close). R1 and R2
           are on the console side too, so the plate has a window over each.

Print: shell back-face down, plate flat. 0.2 mm layers; no supports.
"""
import math, os, sys
from build123d import *

OUT = sys.argv[1] if len(sys.argv) > 1 else "build/case"

# ---- the board (from hw/psx-pio.kicad_pcb and tools/gen_pcb.py) -----------------------------------
KX0, KY0 = 128.5, 107.0                 # KiCad point that maps to (0, 0): the USB end, bottom edge
def at(kx, ky): return (KX0 - kx, KY0 - ky)
BW, BH, BT = 62.0, 35.757, 1.6          # board outline 66.5..128.5 x 71.243..107, 1.6 mm thick
J1 = at(100.0, 100.0)                   # connector centre; body 54.57 x 7.1 (F.Fab), courtyard 55.57 x 8.1
J1_HALF = (27.785 + 0.2, 4.05 + 0.2)    # slot half-size: courtyard + clearance
R_CONSOLE = [(at(123.0, 92.8), 0), (at(117.6, 84.0), 90)]   # R1, R2 (1206, F.Cu): centre, rotation
R_WIN = (4.56 + 0.6, 2.26 + 0.6)        # window: 1206 courtyard + clearance
MOD_Y = KY0 - 83.543                    # module axis (the module runs along x from the USB end)
USB_Z = BT + 1.0 + 1.6                  # receptacle centre: board back + module PCB + half a USB-C shell

# ---- the case ------------------------------------------------------------------------------------
CLR = 0.3                               # board to wall
WALL = 1.6                              # side walls
BACK = 1.6                              # back wall
CAV = 5.5                               # room behind the board: module (1 mm) + USB-C (3.2) + margin
PLATE = 1.2                             # console-side wall: 6 layers at 0.2 mm
RIM = 0.4                               # shell rim proud of the plate, carrying the snap ridges
LEDGE = 0.6                             # board support along the top, bottom and far edges
SNAP = 0.45                             # ridge height
FIT = 0.15                              # plate to shell, per side
USB_HOLE = (13.5, 9.5, 2.0)             # y size, z size, corner radius: fits chunky USB-C/micro-B overmolds
BTN_WIN = (3.0, 17.0, 14.0, 2.0)        # button window: x from, x to, y size (centred on the module), radius
ENGRAVE = 0.6
FONT = "/System/Library/Fonts/Supplemental/Arial Rounded Bold.ttf"

X0, X1 = -CLR - WALL, BW + CLR + WALL
Y0, Y1 = -CLR - WALL, BH + CLR + WALL
Z0 = -(PLATE + RIM)                     # console-side rim
ZB = BT + CAV                           # inside of the back
Z1 = ZB + BACK                          # outside of the back
IX0, IX1, IY0, IY1 = -CLR, BW + CLR, -CLR, BH + CLR


def box(x0, x1, y0, y1, z0, z1):
    return Pos((x0 + x1) / 2, (y0 + y1) / 2, (z0 + z1) / 2) * Box(x1 - x0, y1 - y0, z1 - z0)


def rounded_prism(x0, x1, y0, y1, z0, z1, r):
    sk = Pos((x0 + x1) / 2, (y0 + y1) / 2) * RectangleRounded(x1 - x0, y1 - y0, r)
    return Pos(0, 0, z0) * extrude(sk, z1 - z0)


def snowflake(cx, cy, r, w):
    """Six arms with two pairs of branches each, as a flat face."""
    parts = []
    for k in range(6):
        a = k * 60
        arm = Rot(0, 0, a) * Pos(r / 2, 0) * Rectangle(r, w)
        parts.append(arm)
        for f, L in ((0.45, 0.38 * r), (0.72, 0.26 * r)):
            for s in (1, -1):
                br = Rot(0, 0, a) * Pos(f * r, 0) * Rot(0, 0, s * 55) * Pos(L / 2, 0) * Rectangle(L, w * 0.85)
                parts.append(br)
    parts.append(RegularPolygon(w * 1.6, 6))
    face = parts[0]
    for p in parts[1:]:
        face = face + p
    return Pos(cx, cy) * face


def ridge(x0, x1, y0, y1, inward):
    """A snap ridge on the inside of the rim: full height SNAP at the plate's face (z = -PLATE), nothing
    at the rim's edge (z = Z0), so each layer prints no wider than the one below (back-face down)."""
    dx, dy = inward
    pts = [(0, 0), (SNAP, 0), (0, -RIM)]  # (inward, z) profile
    length = (x1 - x0) if dx == 0 else (y1 - y0)
    if dx == 0:  # along x, on the top or bottom wall
        prof = Plane.YZ * Polyline(*[(p[0] * dy, p[1]) for p in pts], close=True)
        solid = extrude(make_face(prof), length)
        return Pos(x0, y0, -PLATE) * solid
    prof = Plane.XZ * Polyline(*[(p[0] * dx, p[1]) for p in pts], close=True)
    solid = extrude(make_face(prof), length)
    return Pos(x0, y0 - solid.bounding_box().min.Y, -PLATE) * solid   # mirrored profiles flip the extrude


def shell():
    s = rounded_prism(X0, X1, Y0, Y1, Z0, Z1, 2.5)
    s = fillet(s.edges().group_by(Axis.Z)[-1], 0.8)                 # soften the back's outer edge
    s -= rounded_prism(IX0, IX1, IY0, IY1, Z0 - 1, ZB, 0.6)        # the cavity, open to the console
    # ledges: top, bottom and the far end (the module overhangs the USB end)
    s += box(IX0, IX1, IY1 - CLR - LEDGE, IY1, BT, ZB)
    s += box(IX0, IX1, IY0, IY0 + CLR + LEDGE, BT, ZB)
    s += box(IX1 - CLR - LEDGE, IX1, IY0, IY1, BT, ZB)
    # USB opening in the end wall, centred on the receptacle, open through the back's edge if it reaches
    uy, uz, ur = USB_HOLE
    s -= Pos(X0 - 1, MOD_Y, USB_Z) * Rot(0, 90, 0) * extrude(RectangleRounded(uz, uy, ur), WALL + CLR + 2)
    # snap ridges at the rim (none on the USB end wall)
    s += ridge(12, 22, IY1, IY1, (0, -1))
    s += ridge(40, 50, IY1, IY1, (0, -1))
    s += ridge(IX1, IX1, BH / 2 - 5, BH / 2 + 5, (-1, 0))
    s += ridge(IX0, IX0, 20, 29, (1, 0))      # the end wall is solid at rim height, below the USB opening
    # a fingernail notch at the far end, to lift the plate out
    s -= Pos(X1, BH / 2 + 10, Z0) * Cylinder(1.8, 2 * RIM + 0.6, align=(Align.CENTER, Align.CENTER, Align.CENTER))
    # back: button window over the module's USB end
    bx0, bx1, by, br = BTN_WIN
    s -= rounded_prism(bx0, bx1, MOD_Y - by / 2, MOD_Y + by / 2, ZB - 1, Z1 + 1, br)
    # back: branding, engraved
    marks = []
    sf = snowflake(BW - 8.5, MOD_Y - 4.0, 6.8, 1.15)
    marks.append(sf)
    name = Text("Ice Fairy", 6.0, font_path=FONT, align=(Align.MIN, Align.CENTER))
    bb = name.bounding_box()
    x_from, x_to = bx1 + 3.0, BW - 17.5
    k = min(1.0, (x_to - x_from) / bb.size.X)
    name = Pos(x_from, MOD_Y - 4.0) * scale(name, k)
    marks.append(name)
    top = Text("TOP", 3.0, font_path=FONT, align=(Align.MIN, Align.CENTER))
    arrow = Pos(-2.6, 0) * RegularPolygon(1.6, 3, rotation=90)
    tag = Pos(x_from + 2.6, BH - 3.6) * (top + arrow)
    marks.append(tag)
    for m in marks:
        s -= Pos(0, 0, Z1 - ENGRAVE) * extrude(m, ENGRAVE + 1)
    return s


def plate():
    px0, px1, py0, py1 = IX0 + FIT, IX1 - FIT, IY0 + FIT, IY1 - FIT
    jx, jy = J1
    py0 = jy + J1_HALF[1]                                         # starts just above J1
    p = rounded_prism(px0, px1, py0, py1, -PLATE, 0, 0.45)
    for (rx, ry), rot in R_CONSOLE:                               # windows over R1 and R2
        p -= Pos(rx, ry, -PLATE / 2) * Rot(0, 0, rot) * Box(R_WIN[0], R_WIN[1], PLATE + 2)
    label = Text("CONSOLE SIDE", 2.4, font_path=FONT, align=(Align.CENTER, Align.CENTER))
    label = Pos(BW / 2 + 4, BH - 6.0) * Rot(0, 0, 0) * mirror(label, Plane.YZ)   # reads from the console side
    p -= Pos(0, 0, -PLATE) * extrude(label, 0.4)
    return p


def main():
    os.makedirs(OUT, exist_ok=True)
    sh, pl = shell(), plate()
    for name, part in (("ice-fairy-shell", sh), ("ice-fairy-plate", pl)):
        export_step(part, os.path.join(OUT, name + ".step"))
        export_stl(part, os.path.join(OUT, name + ".stl"), tolerance=0.02, angular_tolerance=0.1)
        bb = part.bounding_box()
        print(f"{name}: {bb.size.X:.2f} x {bb.size.Y:.2f} x {bb.size.Z:.2f} mm, volume {part.volume / 1000:.2f} cm3")
    asm = Compound(children=[sh, pl])
    export_step(asm, os.path.join(OUT, "ice-fairy-case.step"))
    print(f"outer: {X1 - X0:.2f} x {Y1 - Y0:.2f} x {Z1 - Z0:.2f} mm; console-side wall {PLATE} mm, rim {RIM} mm")


if __name__ == "__main__":
    main()
