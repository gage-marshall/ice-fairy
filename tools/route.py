#!/Applications/KiCad/KiCad.app/Contents/Frameworks/Python.framework/Versions/3.9/bin/python3
"""Route the PSX PIO board (run after gen.py and gen_pcb.py, with KiCad's bundled Python).

Hand-planned, deterministic routing. The plan (docs/design.md, "Routing"):
  * B.Cu "gap" (between the module's GP0-15 row and the connector): straight drops for /CS0, /RESET,
    A0, A8, A12; top-row data D0/D2/D4/D6 and /RD jog into the gaps between module pads and run up
    under the module (B.Cu) to far-row pads.
  * F.Cu "field" above the connector: top-row A2/A4/A6/A10 fan right to vias under GP4/5/6/8.
  * The connector's bottom row can only escape downward. Address bits go left on B.Cu lanes, data and
    /WR0 on F.Cu lanes, up the left strip, then right across the field to vias. /IRQ10 and D3 go right
    on B.Cu and up between the connector's last column and the right board lock.
  * GND fill on both layers, plus stitching vias.
Every lane is nested so that nothing crosses on one layer.
"""
import os, sys
import pcbnew

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gen

PCB = os.path.join(gen.HW, f"{gen.PROJECT}.kicad_pcb")
MM, TOMM = pcbnew.FromMM, pcbnew.ToMM
W_SIG, W_PWR = 0.2, 0.3
VIA_D, VIA_DRILL = 0.6, 0.3

board = pcbnew.LoadBoard(PCB)          # must be a freshly placed board: run tools/build.sh
assert not list(board.GetTracks()), "board already routed: run tools/build.sh (gen_pcb.py first)"
FP = {fp.GetReference(): fp for fp in board.GetFootprints()}
F, B = pcbnew.F_Cu, pcbnew.B_Cu

def pad(ref, num):
    p = [p for p in FP[ref].Pads() if p.GetNumber() == str(num)]
    assert p, (ref, num)
    return p[0]

def P(ref, num):
    q = pad(ref, num).GetPosition()
    return (TOMM(q.x), TOMM(q.y))

def netof(ref, num):
    return pad(ref, num).GetNet()

def v2(p):
    return pcbnew.VECTOR2I(MM(p[0]), MM(p[1]))

def path(net, layer, pts, w=W_SIG):
    for a, b in zip(pts, pts[1:]):
        t = pcbnew.PCB_TRACK(board)
        t.SetStart(v2(a)); t.SetEnd(v2(b))
        t.SetWidth(MM(w)); t.SetLayer(layer); t.SetNet(net)
        board.Add(t)

def via(net, p):
    v = pcbnew.PCB_VIA(board)
    v.SetPosition(v2(p)); v.SetWidth(MM(VIA_D)); v.SetDrill(MM(VIA_DRILL))
    v.SetLayerPair(F, B); v.SetNet(net)
    v.SetFrontTentingMode(pcbnew.TENTING_MODE_TENTED)    # tented both sides: several sit under the module
    v.SetBackTentingMode(pcbnew.TENTING_MODE_TENTED)
    board.Add(v)

GP = gen.PICO_GPIO_PIN
def mod(sig):                     # module pad number carrying a signal
    return GP[gen.GPIO_MAP[sig]]
def jpin(sig):                    # connector pin of a signal
    return next(p for p, s in gen.PSX_PINS.items() if s == sig)

# key coordinates (mm), all taken from the placed pads
ROW_B = P("A1", 1)[1]             # module GP0-15 row (faces the connector)
ROW_F = P("A1", 21)[1]            # module far row
PAD_HALF = 1.6                    # hand-solder pads are 3.2 mm long across the row
VIA_B = ROW_B - PAD_HALF - 0.73   # via row just inside the GP0-15 row
VIA_F = ROW_F + PAD_HALF + 0.7    # via row just inside the far row
GAP = 95.55                       # B.Cu jog lane between module pads and connector
UNDER = [104.0, 104.45, 104.9, 105.35, 105.8, 106.25]   # lanes under the connector

def drop(sig, layer=B):
    """Straight connector pin -> module pad (pads nearly aligned)."""
    a, b = P("J1", jpin(sig)), P("A1", mod(sig))
    path(netof("J1", jpin(sig)), layer, [a, b])

def via_to_pad(sig, vy):
    """Via at (pad x, vy) and a B.Cu stub into the module pad."""
    px, py = P("A1", mod(sig))
    n = netof("A1", mod(sig))
    via(n, (px, vy))
    path(n, B, [(px, vy), (px, py)])
    return px

# ---- B.Cu straight drops -----------------------------------------------------------------------
for s in ("/CS0", "/RESET", "A0", "A8", "A12"):
    drop(s)

# ---- top-row data and /RD: jog into module-pad gaps, run up under the module on B.Cu -------------
def gap_x(left_pad, right_pad):
    return (P("A1", left_pad)[0] + P("A1", right_pad)[0]) / 2

def top_data(sig, gx, lane, diag_start=89.9):
    j = P("J1", jpin(sig)); tx, ty = P("A1", mod(sig)); n = netof("J1", jpin(sig))
    dx = abs(gx - tx)
    pts = [j, (j[0], lane), (gx, lane), (gx, diag_start)]
    if dx > 1e-6:
        pts.append((tx, diag_start - dx))
    pts.append((tx, ty))
    path(n, B, pts)

# module pads around the gaps: GP3=pin5, GP4=pin6, GP5=pin7, GND=pin8, GP6=pin9, GND=pin18, GP13=pin17
top_data("D0", gap_x(5, 6), GAP)
top_data("D2", gap_x(6, 7), GAP)
top_data("D4", gap_x(7, 8), GAP)
top_data("D6", gap_x(8, 9), 96.0)       # below D4's lane: D4's jog crosses D6's column
top_data("/RD", gap_x(18, 17), GAP)

# ---- F.Cu field: top-row A2/A4/A6/A10 fan right to vias under GP4/5/6/8 ------------------------
for sig, lane in (("A2", 95.65), ("A4", 95.2), ("A6", 94.75), ("A10", 94.3)):
    j = P("J1", jpin(sig)); n = netof("J1", jpin(sig))
    tx = via_to_pad(sig, VIA_B)
    path(n, F, [j, (j[0], lane), (tx, lane), (tx, VIA_B)])

# ---- bottom row, address bits: B.Cu lanes left, up the strip, via, F.Cu right to vias ----------
#   (rightmost source = lowest lane = outermost riser = highest field lane)
LEFT_ADDR = [  # sig, under-lane, riser x, field lane (None: stays on B.Cu to a far-row pad)
    ("A11", UNDER[0], 72.0, 93.8),
    ("A9",  UNDER[1], 71.3, 93.15),
    ("A7",  UNDER[2], 70.6, 92.5),
    ("A5",  UNDER[3], 69.9, 91.85),
    ("A3",  UNDER[4], 69.2, 91.2),
    ("A1",  UNDER[5], 68.5, None),
]
for sig, ul, rx, fl in LEFT_ADDR:
    j = P("J1", jpin(sig)); n = netof("J1", jpin(sig))
    tx, ty = P("A1", mod(sig))
    if fl is None:                                  # A1 -> GP16 (far row, module's left end)
        path(n, B, [j, (j[0], ul), (rx, ul), (rx, 74.0), (tx - 0.8, 74.0), (tx, ty)])
        continue
    path(n, B, [j, (j[0], ul), (rx, ul), (rx, fl)])
    via(n, (rx, fl))
    tx = via_to_pad(sig, VIA_B)
    path(n, F, [(rx, fl), (tx, fl), (tx, VIA_B)])

# ---- bottom row, data and /WR0: F.Cu lanes left, up the strip, right, up to far-row vias -------
LEFT_DATA = [  # sig, under-lane, riser x, field lane
    ("/WR0", UNDER[0], 68.5, 89.6),
    ("D7",   UNDER[1], 68.05, 89.15),
    ("D5",   UNDER[2], 67.6, 88.7),
    ("D1",   UNDER[3], 67.15, 88.25),
]
for sig, ul, rx, fl in LEFT_DATA:
    j = P("J1", jpin(sig)); n = netof("J1", jpin(sig))
    tx = via_to_pad(sig, VIA_F)
    path(n, F, [j, (j[0], ul), (rx, ul), (rx, fl), (tx, fl), (tx, VIA_F)])

# ---- right side: /IRQ10 -> GP1 and D3 -> GP0, B.Cu around the connector's right end ------------
j = P("J1", jpin("/IRQ10")); t = P("A1", mod("/IRQ10"))
path(netof("J1", jpin("/IRQ10")), B, [j, (j[0], UNDER[0]), (122.2, UNDER[0]), (122.2, 95.6), (t[0], 95.6), t])
j = P("J1", jpin("D3")); t = P("A1", mod("D3"))
path(netof("J1", jpin("D3")), B, [j, (j[0], UNDER[1]), (123.7, UNDER[1]), (123.7, 96.4), (t[0], 96.4), t])

# ---- pull-ups (DNP) and +3V3 ------------------------------------------------------------------
v3 = netof("A1", 36)
p36 = P("A1", 36)
via(v3, (p36[0], VIA_F + 0.15))
path(v3, B, [p36, (p36[0], VIA_F + 0.15)], W_PWR)
r1a, r1b = P("R1", 1), P("R1", 2)
r2a, r2b = P("R2", 1), P("R2", 2)
TRUNK_X = 119.3
path(v3, F, [(p36[0], VIA_F + 0.15), (TRUNK_X, VIA_F + 0.15), (TRUNK_X, r1a[1]), r1a], W_PWR)
path(v3, F, [r2a, (TRUNK_X, r2a[1])], W_PWR)
jr = P("J1", jpin("/RESET"))
path(netof("R2", 2), F, [r2b, (r2b[0], 95.4), (jr[0], 95.4), jr])
gp1 = P("A1", mod("/IRQ10"))
via(netof("R1", 2), (gp1[0], VIA_B + 0.1))
path(netof("R1", 2), F, [r1b, (gp1[0], r1b[1] - 0.9), (gp1[0], VIA_B + 0.1)])
path(netof("R1", 2), B, [(gp1[0], VIA_B + 0.1), gp1])

# ---- GND ties the fill cannot reach (inner-row connector pins) ---------------------------------
gnd = board.FindNet("GND")
j19, j16, j50, j1, j35 = (P("J1", n) for n in (19, 16, 50, 1, 35))
path(gnd, B, [j19, (j19[0], 95.6), (P("A1", 13)[0], 94.4), P("A1", 13)])   # pin 19 -> module GND pin 13
path(gnd, B, [j50, j16])                                                    # pin 50 -> pin 16 (same column)
path(gnd, B, [j1, (j1[0], 96.0), (P("A1", 3)[0], 94.9), P("A1", 3)])       # pin 1 -> module GND pin 3
path(gnd, F, [j1, j35])                                                     # pin 1 -> pin 35
j53, j5 = P("J1", 53), P("J1", 5)
path(gnd, B, [j19, j53])                                                    # pin 19 -> pin 53 (same column)
path(gnd, F, [j5, (j5[0], 95.3)])                                           # pin 5 -> F.Cu fill above
for n in gen.GND_PINS:                                                      # solid (not thermal) to the fill:
    pad("J1", n).SetLocalZoneConnection(pcbnew.ZONE_CONNECTION_FULL)        # inner pins have no room for spokes

# ---- GND fill on both layers + stitching --------------------------------------------------------
bb = board.GetBoardEdgesBoundingBox()

def zone(layer):
    z = pcbnew.ZONE(board)
    z.SetLayer(layer); z.SetNet(gnd)
    z.SetLocalClearance(MM(0.25)); z.SetMinThickness(MM(0.2))
    z.SetThermalReliefGap(MM(0.25)); z.SetThermalReliefSpokeWidth(MM(0.3))
    z.SetPadConnection(pcbnew.ZONE_CONNECTION_THERMAL)
    z.SetIslandRemovalMode(pcbnew.ISLAND_REMOVAL_MODE_ALWAYS)
    ol = z.Outline(); ol.NewOutline()
    for x, y in ((bb.GetLeft(), bb.GetTop()), (bb.GetRight(), bb.GetTop()),
                 (bb.GetRight(), bb.GetBottom()), (bb.GetLeft(), bb.GetBottom())):
        ol.Append(x, y)
    board.Add(z)
    return z

zones = [zone(F), zone(B)]
def fill():
    pcbnew.ZONE_FILLER(board).Fill(board.Zones())
fill()

def inside_both(x, y, margin):
    pts = [(x, y), (x + margin, y), (x - margin, y), (x, y + margin), (x, y - margin),
           (x + margin * .7, y + margin * .7), (x - margin * .7, y - margin * .7),
           (x + margin * .7, y - margin * .7), (x - margin * .7, y + margin * .7)]
    for z in zones:
        polys = z.GetFilledPolysList(z.GetLayer())
        for px, py in pts:
            if not polys.Contains(v2((px, py))):
                return False
    return True

PADS = [(TOMM(p.GetPosition().x), TOMM(p.GetPosition().y), TOMM(max(p.GetSize().x, p.GetSize().y)) / 2)
        for fp in board.GetFootprints() for p in fp.Pads()]
def clear_of_pads(x, y):
    return all((x - a) ** 2 + (y - b) ** 2 > (r + VIA_D / 2 + 0.4) ** 2 for a, b, r in PADS)

stitched = []
y = TOMM(bb.GetTop()) + 1.0
while y < TOMM(bb.GetBottom()) - 0.9:
    x = TOMM(bb.GetLeft()) + 1.0
    while x < TOMM(bb.GetRight()) - 0.9:
        if clear_of_pads(x, y) and inside_both(x, y, VIA_D / 2 + 0.3) and all((x - a) ** 2 + (y - b) ** 2 > 2.5 ** 2 for a, b in stitched):
            via(gnd, (x, y)); stitched.append((x, y))
        x += 0.5
    y += 0.5
fill()

board.Save(PCB)
print(f"routed: {len(list(board.GetTracks()))} track/via items, {len(stitched)} stitching vias")
