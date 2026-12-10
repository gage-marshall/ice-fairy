#!/bin/sh
# Regenerate everything from tools/*.py, then check it: schematic -> placement -> routing -> ERC/DRC.
set -e
cd "$(dirname "$0")/.."
KPY=/Applications/KiCad/KiCad.app/Contents/Frameworks/Python.framework/Versions/3.9/bin/python3
KCLI=/Applications/KiCad/KiCad.app/Contents/MacOS/kicad-cli
quiet() { grep -v -i -e fontconfig -e stdpbase -e "swig/python detected" || true; }
python3 tools/gen.py
$KPY tools/gen_pcb.py 2>&1 | quiet
$KPY tools/route.py 2>&1 | quiet
mkdir -p build
$KCLI sch erc --severity-all -o build/erc.rpt hw/psx-pio.kicad_sch 2>&1 | quiet
$KCLI pcb drc --schematic-parity --severity-all -o build/drc.rpt hw/psx-pio.kicad_pcb 2>&1 | quiet
# Fab outputs: gerbers + drill, zipped
rm -rf build/fab && mkdir -p build/fab
$KCLI pcb export gerbers --layers F.Cu,B.Cu,F.Mask,B.Mask,F.Silkscreen,B.Silkscreen,F.Paste,B.Paste,Edge.Cuts \
  --subtract-soldermask -o build/fab/ hw/psx-pio.kicad_pcb 2>&1 | quiet >/dev/null
$KCLI pcb export drill --format excellon --excellon-separate-th -o build/fab/ hw/psx-pio.kicad_pcb 2>&1 | quiet >/dev/null
(cd build/fab && rm -f ../psx-pio-gerbers.zip && zip -q ../psx-pio-gerbers.zip *)
$KCLI sch export bom -o build/bom.csv hw/psx-pio.kicad_sch 2>&1 | quiet >/dev/null
grep -h -E "Found" build/erc.rpt build/drc.rpt || true
