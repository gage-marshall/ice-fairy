#!/Applications/KiCad/KiCad.app/Contents/Frameworks/Python.framework/Versions/3.9/bin/python3
"""Place the PSX PIO board: outline, footprints, nets. Routing is done separately.

Run with KiCad's bundled Python (it provides `pcbnew`), after tools/gen.py:
  /Applications/KiCad/KiCad.app/Contents/Frameworks/Python.framework/Versions/3.9/bin/python3 tools/gen_pcb.py

The schematic is the source of truth: components, footprints, fields and nets come from its netlist
(exported with kicad-cli). This script only decides where things go.

Coordinates are KiCad top view (component side = console side, y down). PSX pin 1 is top-right.
The connector is on F.Cu (console side). Module, pull-ups and test pads are on B.Cu (outward side),
so the USB-C cable and the probe points are reachable with the board plugged in.
"""
import os, re, subprocess, sys, tempfile
import pcbnew

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import gen

HW = gen.HW
KICAD_CLI = "/Applications/KiCad/KiCad.app/Contents/MacOS/kicad-cli"
FP_LIBS = {"psx-pio": os.path.join(HW, "lib", "psx-pio.pretty")}
MM = pcbnew.FromMM

# ---- geometry (mm) ---------------------------------------------------------------------------
J_X, J_Y = 100.0, 100.0            # connector centre
MOD_LEN = 51.0                     # module length
MOD_PAD_REACH = 11.3               # hand-solder pads extend this far from the module's long axis
EDGE_RIGHT = J_X + 28.5            # module's USB end flush with the right edge (the plug overhangs it)
MOD_X = EDGE_RIGHT - MOD_LEN / 2
CONN_TAIL_TOP = J_Y - 2.857 - 0.8  # top of the connector's top tail row
MOD_Y = CONN_TAIL_TOP - 1.5 - MOD_PAD_REACH
EDGE_TOP = MOD_Y - MOD_PAD_REACH - 1.0
EDGE_BOTTOM = J_Y + 7.0            # routing channel under the connector. Console base below that: CHECK
EDGE_LEFT = J_X - 33.5
MOD_LEFT = MOD_X - MOD_LEN / 2
COL_R = EDGE_LEFT + 2.6            # strip left of the module, back side: pull-ups ...
COL_TP = MOD_LEFT - 3.2            # ... and test pads

# ---- netlist ---------------------------------------------------------------------------------
def sexp(text):
    tok = re.findall(r'\(|\)|"(?:[^"\\]|\\.)*"|[^\s()]+', text)
    def parse(i):
        out = []
        while i < len(tok):
            t = tok[i]
            if t == "(":
                sub, i = parse(i + 1)
                out.append(sub)
            elif t == ")":
                return out, i + 1
            else:
                out.append(t[1:-1].replace('\\"', '"') if t.startswith('"') else t)
                i += 1
        return out, i
    return parse(0)[0][0]

def find(node, key):
    return [c for c in node if isinstance(c, list) and c and c[0] == key]

def first(node, key):
    f = find(node, key)
    return f[0] if f else None

def read_netlist():
    sch = os.path.join(HW, f"{gen.PROJECT}.kicad_sch")
    with tempfile.TemporaryDirectory() as td:
        out = os.path.join(td, "n.net")
        subprocess.run([KICAD_CLI, "sch", "export", "netlist", "--format", "kicadsexpr", "-o", out, sch],
                       check=True, capture_output=True)
        root = sexp(open(out).read())
    comps = {}
    for c in find(first(root, "components"), "comp"):
        ref = first(c, "ref")[1]
        fields = {f[1][1]: (f[2] if len(f) > 2 else "") for f in find(first(c, "fields") or [], "field")}
        props = {p[1][1]: (p[2][1] if len(p) > 2 else "") for p in find(c, "property")}
        comps[ref] = dict(value=first(c, "value")[1], footprint=first(c, "footprint")[1],
                          tstamp=first(c, "tstamps")[1], fields=fields, dnp="dnp" in props,
                          exclude_bom="exclude_from_bom" in props)
    nets = {}
    for n in find(first(root, "nets"), "net"):
        name = first(n, "name")[1]
        nets[name] = [(first(nd, "ref")[1], first(nd, "pin")[1]) for nd in find(n, "node")]
    return comps, nets

# ---- board -----------------------------------------------------------------------------------
def load(fpid):
    lib, name = fpid.split(":")
    path = FP_LIBS.get(lib, os.path.join(gen.KFP, f"{lib}.pretty"))
    fp = pcbnew.FootprintLoad(path, name)
    assert fp, fpid
    fp.SetFPID(pcbnew.LIB_ID(lib, name))
    return fp

def main():
    comps, nets = read_netlist()
    board = pcbnew.BOARD()
    board.SetCopperLayerCount(2)
    ds = board.GetDesignSettings()
    ds.SetBoardThickness(MM(1.6))
    ds.m_TrackMinWidth = MM(0.2)
    ds.m_MinClearance = MM(0.15)
    ds.m_ViasMinSize = MM(0.6)
    ds.m_MinThroughDrill = MM(0.3)

    fps = {}
    def place(ref, x, y, angle=0.0, back=False):
        c = comps[ref]
        fp = load(c["footprint"])
        fp.SetReference(ref)
        fp.SetValue(c["value"])
        fp.SetPath(pcbnew.KIID_PATH("/" + c["tstamp"]))
        for k, v in c["fields"].items():
            if k not in ("Footprint", "Datasheet", "Description") and v:
                fp.SetField(k, v)
                fp.GetField(k).SetVisible(False)
        fp.SetDNP(c["dnp"])
        fp.SetExcludedFromBOM(c["exclude_bom"])
        board.Add(fp)
        if back:
            fp.Flip(fp.GetPosition(), pcbnew.FLIP_DIRECTION_LEFT_RIGHT)
        fp.SetOrientationDegrees(angle)
        fp.SetPosition(pcbnew.VECTOR2I(MM(x), MM(y)))
        fps[ref] = fp
        return fp

    place("J1", J_X, J_Y)

    # Module on the back: USB end at +x, GP0-15 row (pins 1-20, address + strobes) facing the connector.
    best = None
    for ang in (0, 90, 180, 270):
        fp = place("A1", MOD_X, MOD_Y, ang, back=True)
        pads = {p.GetNumber(): p.GetPosition() for p in fp.Pads()}
        if pads["1"].x > pads["20"].x and pads["1"].y > pads["40"].y:
            best = ang
        board.Remove(fp)
    assert best is not None
    a1 = place("A1", MOD_X, MOD_Y, best, back=True)
    a1.Reference().SetVisible(False)

    # Pull-up pads (DNP) on the console side, in the free area at the USB end (see route.py)
    place("R1", 123.0, 92.8, 0)       # /IRQ10
    place("R2", 117.6, 84.0, 270)     # /RESET (pad 1 = +3V3 on top)

    missing = set(comps) - set(fps)
    assert not missing, f"not placed: {missing}"

    # nets, straight from the schematic
    for name, nodes in nets.items():
        ni = pcbnew.NETINFO_ITEM(board, name)
        board.Add(ni)
        for ref, pin in nodes:
            hit = [p for p in fps[ref].Pads() if p.GetNumber() == pin]
            assert hit, (ref, pin)
            for p in hit:
                p.SetNet(ni)

    # markings: the connector is unkeyed, so say which way is up (outward side, readable when plugged in)
    def text(s, x, y, layer, size=1.0):
        t = pcbnew.PCB_TEXT(board)
        t.SetText(s); t.SetLayer(layer)
        t.SetTextSize(pcbnew.VECTOR2I(MM(size), MM(size))); t.SetTextThickness(MM(size * 0.15))
        t.SetPosition(pcbnew.VECTOR2I(MM(x), MM(y)))
        if layer == pcbnew.B_SilkS:
            t.SetMirrored(True)
        board.Add(t)
    for i, s in enumerate(("PSX-PIO", "rev A", "TOP ^")):
        text(s, EDGE_LEFT + 5.0, EDGE_TOP + 6.5 + 1.5 * i, pcbnew.B_SilkS, 0.8)
    text("CONSOLE SIDE  TOP ^", J_X - 14.0, EDGE_TOP + 2.0, pcbnew.F_SilkS, 0.9)

    rect = pcbnew.PCB_SHAPE(board)
    rect.SetShape(pcbnew.SHAPE_T_RECT)
    rect.SetStart(pcbnew.VECTOR2I(MM(EDGE_LEFT), MM(EDGE_TOP)))
    rect.SetEnd(pcbnew.VECTOR2I(MM(EDGE_RIGHT), MM(EDGE_BOTTOM)))
    rect.SetLayer(pcbnew.Edge_Cuts)
    rect.SetWidth(MM(0.1))
    board.Add(rect)

    out = os.path.join(HW, f"{gen.PROJECT}.kicad_pcb")
    board.Save(out)
    print(f"saved {out}: {EDGE_RIGHT - EDGE_LEFT:.1f} x {EDGE_BOTTOM - EDGE_TOP:.1f} mm, module angle {best}")

if __name__ == "__main__":
    main()
