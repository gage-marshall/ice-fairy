#!/usr/bin/env python3
"""Generate the KiCad sources for the PSX PIO board.

Writes:
  hw/lib/psx-pio.kicad_sym                         PSX_PIO_Port symbol (68 pins, PSX signal names)
  hw/lib/psx-pio.pretty/TE_1-1734331-7_PSX.kicad_mod  footprint, pads numbered by PSX pin
  hw/psx-pio.kicad_sch                             schematic
  hw/psx-pio.kicad_pro, sym-lib-table, fp-lib-table

The schematic connects parts with net labels at pin ends, not wires, so it can be regenerated
whenever the pin map below changes. Edit PSX_PINS / GPIO_MAP here, not in KiCad.
"""
import os, re, uuid

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
HW = os.path.join(ROOT, "hw")
KSYM = "/Applications/KiCad/KiCad.app/Contents/SharedSupport/symbols"
PROJECT = "psx-pio"

# --------------------------------------------------------------------------------------------
# PSX parallel port, from psx-spx "Pinouts / Parallel Port (PIO) (CN103)", console rear view:
#   top row    1 .. 34  left -> right
#   bottom row 35 .. 68 left -> right
PSX_PINS = {
    1: "GND", 2: "/RESET", 3: "DREQ5", 4: "/CS0", 5: "GND(SBEN)", 6: "D0", 7: "D2", 8: "D4", 9: "D6",
    10: "D8", 11: "D10", 12: "D12", 13: "D14", 14: "A0", 15: "A2", 16: "GND", 17: "+3.5V", 18: "+7.5V",
    19: "GND", 20: "A4", 21: "A6", 22: "A8", 23: "A10", 24: "A12", 25: "A14", 26: "A16", 27: "A18",
    28: "A20", 29: "A22", 30: "/RD", 31: "NC(/IRQ2)", 32: "SYSCK", 33: "BCLK", 34: "GND",
    35: "GND", 36: "DACK5", 37: "/IRQ10", 38: "/WR1", 39: "GND(/CS2)", 40: "D1", 41: "D3", 42: "D5",
    43: "D7", 44: "D9", 45: "D11", 46: "D13", 47: "D15", 48: "A1", 49: "A3", 50: "GND", 51: "+3.5V",
    52: "+7.5V", 53: "GND", 54: "A5", 55: "A7", 56: "A9", 57: "A11", 58: "A13", 59: "A15", 60: "A17",
    61: "A19", 62: "A21", 63: "A23", 64: "/WR0", 65: "NC(/CS5)", 66: "LRCK", 67: "SDIN", 68: "GND",
}
GND_PINS = {1, 5, 16, 19, 34, 35, 50, 53, 68}   # pin 5 (SBEN) is GND on a stock console; tie low

def ov(s):  # "/RD" -> KiCad overbar "~{RD}"
    return "~{%s}" % s[1:] if s.startswith("/") else s

# Signals used by the board -> Pico GPIO (Waveshare RP2350-Plus, Pico 2 pinout). Chosen by the
# routing plan (see docs/design.md, "Routing"):
#   address  = GP4..GP16, one contiguous field, permuted: index = (gpio_in >> 4) & 0x1FFF, and the
#              firmware's window table is built through ADDR_BITS below
#   controls = /CS0 GP3, /RESET GP2, /IRQ10 GP1 (each lands on the pad above or beside its pin)
#   data     = anywhere: the table stores pre-shifted output words
GPIO_MAP = {
    "D3": 0, "/IRQ10": 1, "/RESET": 2, "/CS0": 3,
    "A2": 4, "A4": 5, "A6": 6, "A0": 7, "A10": 8, "A11": 9, "A8": 10, "A12": 11,
    "A9": 12, "A7": 13, "A5": 14, "A3": 15, "A1": 16,
    "D1": 17, "/RD": 18, "D5": 19, "D7": 20, "/WR0": 21, "D6": 22,
    "D4": 26, "D2": 27, "D0": 28,
}
ADDR_SHIFT = 4
# PSX address bit carried by each bit of the 13-bit field (gpio_in >> 4) & 0x1FFF
ADDR_BITS = [int(next(k for k, v in GPIO_MAP.items() if v == ADDR_SHIFT + i)[1:]) for i in range(13)]

# Pico symbol pin number for each GPIO
PICO_GPIO_PIN = {0: 1, 1: 2, 2: 4, 3: 5, 4: 6, 5: 7, 6: 9, 7: 10, 8: 11, 9: 12, 10: 14, 11: 15,
                 12: 16, 13: 17, 14: 19, 15: 20, 16: 21, 17: 22, 18: 24, 19: 25, 20: 26, 21: 27,
                 22: 29, 26: 31, 27: 32, 28: 34}

TEST_POINTS = []   # dropped: every bus signal is exposed on the module's 2.54 mm castellation tabs and the connector tails
PULLUPS = ["/IRQ10", "/RESET"]   # 1206, DNP: the console should pull these up itself

# --------------------------------------------------------------------------------------------
# Footprint: TE 1-1734331-7 (CHAMP .050 Series I, vertical, 68 pos), from TE drawing C-1734331 rev B2.
# Viewed from the component side (= KiCad top view), TE pin 1 is at the right end of the bottom
# contact row; TE 1..34 run right->left in the bottom row, 35..68 right->left in the top row.
# Tails: 4 rows at y = +-0.952, +-2.857 (1.905 apart), 1.27 column pitch, holes 1.00 mm.
# Board locks: 2.60 mm, 4.99 mm outboard of the end columns (span 51.89 = dim B).
#
# Mating mirrors left/right. The board's component side faces the console, so the console rear
# view, flipped horizontally, is what KiCad's top view shows. With the board's "up" equal to the
# console's up: PSX top row 1..34 runs right->left in our top row = TE 35..68, and PSX bottom row
# 35..68 is TE 1..34. Pads are numbered by PSX pin.
#   >>> Verify on the console before ordering: +3.5 V at 17/51, +7.5 V at 18/52, pin 2 low while
#   >>> RESET is pressed.
PITCH, X0 = 1.27, 33 * 1.27 / 2          # X0: x of the right-hand column

def te_xy(te):
    if te <= 34:                     # bottom contact row: tails in the two lower tail rows
        k = te - 1
        return X0 - PITCH * k, (2.857 if k % 2 == 0 else 0.952)
    k = te - 35                      # top contact row: tails in the two upper tail rows
    return X0 - PITCH * k, (-0.952 if k % 2 == 0 else -2.857)

def psx_to_te(p):
    return p + 34 if p <= 34 else p - 34

def footprint():
    U = lambda: str(uuid.uuid4())
    out = ['(footprint "TE_1-1734331-7_PSX"', '\t(version 20240108)', '\t(generator "psx-pio-gen")',
           '\t(layer "F.Cu")',
           '\t(descr "TE 1-1734331-7 CHAMP .050 vertical 68-pos, pads numbered by PSX PIO pin (CN103). Drawing C-1734331 B2")',
           '\t(tags "PSX PIO parallel port CHAMP 1.27mm")',
           '\t(attr through_hole)']
    def txt(kind, s, x, y, layer):
        out.append(f'\t(fp_text {kind} "{s}" (at {x} {y}) (layer "{layer}") (uuid "{U()}")'
                   f' (effects (font (size 1 1) (thickness 0.15))))')
    txt("reference", "REF**", 0, -5.2, "F.SilkS")
    txt("value", "TE_1-1734331-7_PSX", 0, 5.2, "F.Fab")
    hw, hh = 54.57 / 2, 7.10 / 2
    def rect(layer, w, h, width):
        out.append(f'\t(fp_rect (start {-w} {-h}) (end {w} {h}) (stroke (width {width}) (type solid))'
                   f' (fill none) (layer "{layer}") (uuid "{U()}"))')
    rect("F.Fab", round(hw, 3), round(hh, 3), 0.1)
    rect("F.CrtYd", round(hw + 0.5, 3), round(hh + 0.5, 3), 0.05)
    # silk: long sides only, clear of the tail pads (y +-3.66) and the board locks (x +-24.25..27.65)
    for y in (-4.0, 4.0):
        out.append(f'\t(fp_line (start -23.8 {y}) (end 23.8 {y}) (stroke (width 0.12) (type solid))'
                   f' (layer "F.SilkS") (uuid "{U()}"))')
    # pin-1 marker (PSX pin 1 = top right in top view)
    x1, y1 = te_xy(psx_to_te(1))
    out.append(f'\t(fp_circle (center {round(x1, 3)} -4.6) (end {round(x1 + 0.3, 3)} -4.6)'
               f' (stroke (width 0.12) (type solid)) (fill solid) (layer "F.SilkS") (uuid "{U()}"))')
    txt("user", "PSX 1", round(x1 - 2.6, 3), -4.9, "F.SilkS")
    txt("user", "CONSOLE SIDE", 0, 0, "F.Fab")
    for p in range(1, 69):
        x, y = te_xy(psx_to_te(p))
        shape = "rect" if p == 1 else "circle"
        out.append(f'\t(pad "{p}" thru_hole {shape} (at {round(x, 4)} {round(y, 4)}) (size 1.6 1.6)'
                   f' (drill 1.0) (layers "*.Cu" "*.Mask") (uuid "{U()}"))')
    for x in (X0 + 4.99, -X0 - 4.99):
        out.append(f'\t(pad "MP" thru_hole circle (at {round(x, 4)} 0) (size 3.4 3.4) (drill 2.6)'
                   f' (layers "*.Cu" "*.Mask") (uuid "{U()}"))')
    out.append('\t(model "${KIPRJMOD}/lib/3d/TE_1-1734331-7.step" (offset (xyz 0 0 10)) (scale (xyz 1 1 1)) (rotate (xyz 0 0 0)))')
    out.append(')')
    return "\n".join(out) + "\n"

# --------------------------------------------------------------------------------------------
# Symbols
def lib_symbol(libfile, name):
    t = open(os.path.join(KSYM, libfile)).read()
    i = t.find(f'(symbol "{name}"')
    assert i >= 0, name
    d = 0
    for j in range(i, len(t)):
        if t[j] == "(":
            d += 1
        elif t[j] == ")":
            d -= 1
            if d == 0:
                break
    return t[i:j + 1]

def pins_of(symtext):
    pins = {}
    for m in re.finditer(r'\(pin \w+ \w+\s*\(at ([-\d.]+) ([-\d.]+) (\d+)\).*?\(number "([^"]*)"', symtext, re.S):
        pins.setdefault(m.group(4), (float(m.group(1)), float(m.group(2)), int(m.group(3))))
    return pins

def psx_symbol(name="PSX_PIO_Port"):
    L = [f'(symbol "{name}"', '\t(pin_names (offset 1.016))', '\t(exclude_from_sim no) (in_bom yes) (on_board yes)',
         '\t(property "Reference" "J" (at 0 45.72 0) (effects (font (size 1.27 1.27))))',
         f'\t(property "Value" "{name}" (at 0 -45.72 0) (effects (font (size 1.27 1.27))))',
         '\t(property "Footprint" "psx-pio:TE_1-1734331-7_PSX" (at 0 0 0) (effects (font (size 1.27 1.27)) (hide yes)))',
         '\t(property "Datasheet" "https://psx-spx.consoledev.net/pinouts/" (at 0 0 0) (effects (font (size 1.27 1.27)) (hide yes)))',
         '\t(property "Description" "PlayStation parallel I/O port (CN103), mating side; pin numbers are PSX pins" (at 0 0 0) (effects (font (size 1.27 1.27)) (hide yes)))',
         f'\t(symbol "{name}_0_1"',
         '\t\t(rectangle (start -10.16 44.45) (end 10.16 -44.45) (stroke (width 0.254) (type default)) (fill (type background)))',
         '\t)', f'\t(symbol "{name}_1_1"']
    for p in range(1, 69):
        if p <= 34:
            x, y, a = -15.24, 41.91 - 2.54 * (p - 1), 0
        else:
            x, y, a = 15.24, 41.91 - 2.54 * (p - 35), 180
        L.append(f'\t\t(pin passive line (at {x} {round(y, 2)} {a}) (length 5.08)'
                 f' (name "{ov(PSX_PINS[p])}" (effects (font (size 1.27 1.27))))'
                 f' (number "{p}" (effects (font (size 1.27 1.27)))))')
    L += ['\t)', ')']
    return "\n".join(L)

# --------------------------------------------------------------------------------------------
# Schematic
ROOT_UUID = "6f1c2a3e-5b7d-4c11-9a2e-0b5e7d3f1a01"   # fixed so regenerating keeps the same root

NS = uuid.UUID("2b0f7c4e-9d1a-4f6b-8e3c-5a7d9e1f2c30")

def gen_schematic():
    ctr = [0]
    def U():
        ctr[0] += 1
        return str(uuid.uuid5(NS, f"item{ctr[0]}"))
    psx = psx_symbol()
    libs = {
        "psx-pio:PSX_PIO_Port": psx,
        "MCU_Module:RaspberryPi_Pico": lib_symbol("MCU_Module.kicad_sym", "RaspberryPi_Pico"),
        "Device:R": lib_symbol("Device.kicad_sym", "R"),
        "power:GND": lib_symbol("power.kicad_sym", "GND"),
        "power:+3V3": lib_symbol("power.kicad_sym", "+3V3"),
        "Connector:TestPoint": lib_symbol("Connector.kicad_sym", "TestPoint"),
    }
    pins = {k: pins_of(v) for k, v in libs.items()}
    body, refs = [], {}

    def place(lib, ref, value, x, y, fp, extra_props=(), dnp=False, rot=0, in_bom=True):
        uid = str(uuid.uuid5(NS, "sym:" + ref))
        props = [("Reference", ref), ("Value", value), ("Footprint", fp), ("Datasheet", "")] + list(extra_props)
        s = [f'(symbol (lib_id "{lib}") (at {x} {y} {rot}) (unit 1) (exclude_from_sim no) (in_bom {"yes" if in_bom else "no"})'
             f' (on_board yes) (dnp {"yes" if dnp else "no"}) (uuid "{uid}")']
        for i, (k, v) in enumerate(props):
            hide = "" if k in ("Reference", "Value") else " (hide yes)"
            dy = {"Reference": -2.54, "Value": 2.54}.get(k, 0)
            s.append(f'\t(property "{k}" "{v}" (at {x} {round(y + dy, 2)} 0) (effects (font (size 1.27 1.27)){hide}))')
        for n in sorted(set(pins[lib])):
            s.append(f'\t(pin "{n}" (uuid "{U()}"))')
        s.append(f'\t(instances (project "{PROJECT}" (path "/{ROOT_UUID}" (reference "{ref}") (unit 1))))')
        s.append(')')
        body.append("\n".join(s))
        refs[ref] = (lib, x, y, rot)

    def pin_xy(ref, num):
        lib, x, y, rot = refs[ref]
        px, py, a = pins[lib][str(num)]
        assert rot == 0
        return round(x + px, 2), round(y - py, 2), a

    def label(net, ref, num):
        x, y, a = pin_xy(ref, num)
        # pin angle 0 = body to the right of the connection point -> label text goes left
        ang, just = (180, "right") if a == 0 else (0, "left")
        body.append(f'(label "{ov(net)}" (at {x} {y} {ang}) (fields_autoplaced yes)'
                    f' (effects (font (size 1.27 1.27)) (justify {just} bottom)) (uuid "{U()}"))')

    def power(lib, ref, x, y):
        place(lib, ref, lib.split(":")[1], x, y, "")

    def noconn(ref, num):
        x, y, _ = pin_xy(ref, num)
        body.append(f'(no_connect (at {x} {y}) (uuid "{U()}"))')

    pwr = [0]
    def pref():
        pwr[0] += 1
        return f"#PWR{pwr[0]:02d}"

    # J1: PSX port
    place("psx-pio:PSX_PIO_Port", "J1", "PSX_PIO_Port", 60.96, 101.6, "psx-pio:TE_1-1734331-7_PSX",
          [("MPN", "TE 1-1734331-7 (trim side triangles)")])
    for p in range(1, 69):
        sig = PSX_PINS[p]
        if p in GND_PINS:
            x, y, _ = pin_xy("J1", p)
            power("power:GND", pref(), x, y)   # GND symbol's pin is at its origin
        elif sig in GPIO_MAP:
            label(sig, "J1", p)
        else:
            noconn("J1", p)

    # A1: Waveshare RP2350-Plus (Pico 2 pinout)
    place("MCU_Module:RaspberryPi_Pico", "A1", "Waveshare RP2350-Plus", 190.5, 101.6,
          "psx-pio:Waveshare_RP2350-Plus_SMD_HandSolder", [("MPN", "Waveshare RP2350-Plus (RP2350A, castellated)")])
    for sig, g in GPIO_MAP.items():
        label(sig, "A1", PICO_GPIO_PIN[g])
    used = {PICO_GPIO_PIN[g] for g in GPIO_MAP.values()}
    for g, pn in PICO_GPIO_PIN.items():
        if pn not in used:
            noconn("A1", pn)
    x, y, _ = pin_xy("A1", 3)
    power("power:GND", pref(), x, y)
    x, y, _ = pin_xy("A1", 36)
    power("power:+3V3", pref(), x, y)
    for pn in (30, 33, 35, 37, 39, 40):    # RUN, AGND (grounded on the module), ADC_VREF, 3V3_EN, VSYS, VBUS
        noconn("A1", pn)

    # R1, R2: pull-up pads (1206, DNP)
    for i, sig in enumerate(PULLUPS):
        ref = f"R{i + 1}"
        place("Device:R", ref, "10k", 251.46, 63.5 + 20.32 * i, "Resistor_SMD:R_1206_3216Metric", dnp=True)
        x, y, _ = pin_xy(ref, 1)
        power("power:+3V3", pref(), x, y)
        label(sig, ref, 2)

    # TP1..: test points
    for i, sig in enumerate(TEST_POINTS):
        ref = f"TP{i + 1}"
        place("Connector:TestPoint", ref, "TestPoint", 251.46 + 10.16 * i, 129.54,
              "TestPoint:TestPoint_Pad_D1.5mm", in_bom=False)
        x, y, _ = pin_xy(ref, 1)
        if sig == "GND":
            power("power:GND", pref(), x, y)
        else:
            label(sig, ref, 1)

    def libsym(name, text):
        # embed under the lib-qualified name; sub-unit names keep the bare name
        bare = name.split(":")[1]
        return text.replace(f'(symbol "{bare}"', f'(symbol "{name}"', 1)

    out = ['(kicad_sch (version 20231120) (generator "eeschema") (generator_version "8.0")',
           f'(uuid "{ROOT_UUID}")', '(paper "A4")',
           '(title_block (title "PSX PIO Interface Board") (rev "A") (comment 1 "Generated by tools/gen.py; edit the script, not this file"))',
           '(lib_symbols']
    out += [libsym(k, v) for k, v in libs.items()]
    out.append(')')
    out += body
    out.append('(sheet_instances (path "/" (page "1")))')
    out.append(')')
    return "\n".join(out) + "\n"

# --------------------------------------------------------------------------------------------
# Module footprint: KiCad's Pico hand-solder footprint (the RP2350-Plus matches the Pico pinout and
# outline, SWD pads D1-D3 included), with the Pico's micro-USB peg holes replaced by a board cutout
# under the USB-C end. The RP2350-Plus's USB-C shell legs sit at about (+-3.6, -19.9) mm, estimated
# from Waveshare's pinout image, so the cutout is oversized. Confirm with calipers.
KFP = "/Applications/KiCad/KiCad.app/Contents/SharedSupport/footprints"
USB_CUTOUT = (-5.5, -22.5, 5.5, -17.0)    # x0 y0 x1 y1, module coordinates

def strip_silk(t):
    """Drop top-level graphics/text on F.SilkS (the stock outline and labels run over the castellations)."""
    out, i, depth, start = [], 0, 0, None
    res, k = [], 0
    while k < len(t):
        c = t[k]
        if c == "(":
            if depth == 1:
                start = k
            depth += 1
        elif c == ")":
            depth -= 1
            if depth == 1 and start is not None:
                item = t[start:k + 1]
                head = re.match(r"\((\w+)", item).group(1)
                if head in ("fp_line", "fp_arc", "fp_circle", "fp_poly", "fp_rect", "fp_text") and '(layer "F.SilkS")' in item:
                    res.append((start, k + 1))
                start = None
        k += 1
    for a, b in reversed(res):
        t = t[:a] + t[b:]
    return t

def module_footprint():
    t = open(os.path.join(KFP, "Module.pretty", "RaspberryPi_Pico_SMD_HandSolder.kicad_mod")).read()
    out, i = [], 0
    while True:           # drop every np_thru_hole pad (top-level s-expressions)
        j = t.find('(pad "" np_thru_hole', i)
        if j < 0:
            out.append(t[i:]); break
        out.append(t[i:j]); d = 0
        for k in range(j, len(t)):
            if t[k] == "(": d += 1
            elif t[k] == ")":
                d -= 1
                if d == 0: break
        i = k + 1
    t = "".join(out)
    t = strip_silk(t)
    t = t.replace('(footprint "RaspberryPi_Pico_SMD_HandSolder"', '(footprint "Waveshare_RP2350-Plus_SMD_HandSolder"', 1)
    x0, y0, x1, y1 = USB_CUTOUT
    cut = (f'\t(fp_rect (start {x0} {y0}) (end {x1} {y1}) (stroke (width 0.1) (type solid)) (fill none)'
           f' (layer "Edge.Cuts") (uuid "{uuid.uuid4()}"))\n'
           f'\t(fp_text user "USB-C LEG CUTOUT" (at 0 {(y0 + y1) / 2}) (layer "F.Fab") (uuid "{uuid.uuid4()}")'
           f' (effects (font (size 0.8 0.8) (thickness 0.12))))\n')
    k = t.rfind(")")
    return t[:k] + cut + t[k:]

# Design rules: ordinary 2-layer capability at any fab (PCBWay, OSH Park, Aisler, JLC...).
PROJECT_SETTINGS = {
    "meta": {"filename": f"{PROJECT}.kicad_pro", "version": 3},
    "board": {"design_settings": {"rules": {
        "min_clearance": 0.15, "min_track_width": 0.2, "min_via_diameter": 0.6, "min_through_hole_diameter": 0.3,
        "min_copper_edge_clearance": 0.3, "min_hole_clearance": 0.25, "min_hole_to_hole": 0.25,
        "min_via_annular_width": 0.1, "min_silk_clearance": 0.0}}},
    "net_settings": {"classes": [{"name": "Default", "clearance": 0.2, "track_width": 0.2,
                                  "via_diameter": 0.6, "via_drill": 0.3, "priority": 2147483647}],
                     "meta": {"version": 4}},
}

def pins_header():
    """fw/src/pins_gen.h: the GPIO map for the firmware, from GPIO_MAP (the same map the board is routed to)."""
    g = GPIO_MAP
    data = [g[f"D{i}"] for i in range(8)]
    L = ["/* Generated by tools/gen.py from GPIO_MAP: the pin map the board is routed to. Do not edit. */",
         "#pragma once", ""]
    for name, pin in sorted(g.items(), key=lambda kv: kv[1]):
        L.append(f"#define PIN_{name.replace('/', 'N')} {pin}")
    L += ["", f"#define DATA_MASK 0x{sum(1 << p for p in data):08X}u",
          f"#define ADDR_SHIFT {ADDR_SHIFT}", "#define ADDR_FIELD_BITS 13",
          "/* data bit i is on GPIO DATA_PINS[i] */",
          "static const unsigned char DATA_PINS[8] = {" + ", ".join(map(str, data)) + "};",
          "/* bit i of the address field (gpio_in >> ADDR_SHIFT) carries PSX address bit ADDR_BITS[i] */",
          "static const unsigned char ADDR_BITS[13] = {" + ", ".join(map(str, ADDR_BITS)) + "};", ""]
    return "\n".join(L)

def main():
    os.makedirs(os.path.join(ROOT, "fw", "src"), exist_ok=True)
    open(os.path.join(ROOT, "fw", "src", "pins_gen.h"), "w").write(pins_header())
    os.makedirs(os.path.join(HW, "lib", "psx-pio.pretty"), exist_ok=True)
    os.makedirs(os.path.join(HW, "lib", "3d"), exist_ok=True)
    w = lambda p, s: open(os.path.join(HW, p), "w").write(s)
    w("lib/psx-pio.kicad_sym", '(kicad_symbol_lib (version 20231120) (generator "psx-pio-gen")\n'
      + psx_symbol() + '\n)\n')
    w("lib/psx-pio.pretty/TE_1-1734331-7_PSX.kicad_mod", footprint())
    w("lib/psx-pio.pretty/Waveshare_RP2350-Plus_SMD_HandSolder.kicad_mod", module_footprint())
    w(f"{PROJECT}.kicad_sch", gen_schematic())
    if not os.path.exists(os.path.join(HW, f"{PROJECT}.kicad_pro")):
        import json
        w(f"{PROJECT}.kicad_pro", json.dumps(PROJECT_SETTINGS, indent=2) + "\n")
    w("sym-lib-table", '(sym_lib_table\n  (version 7)\n  (lib (name "psx-pio")(type "KiCad")'
      '(uri "${KIPRJMOD}/lib/psx-pio.kicad_sym")(options "")(descr "PSX PIO board"))\n)\n')
    w("fp-lib-table", '(fp_lib_table\n  (version 7)\n  (lib (name "psx-pio")(type "KiCad")'
      '(uri "${KIPRJMOD}/lib/psx-pio.pretty")(options "")(descr "PSX PIO board"))\n)\n')
    print("wrote", HW)

if __name__ == "__main__":
    main()
