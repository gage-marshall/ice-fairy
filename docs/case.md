# Ice Fairy enclosure

A two-part printed case for the rev A board: a **shell** (walls and back) and a thin **plate** on the console side.
`tools/mkcase.py` generates both from the board's KiCad geometry:

```
python3.12 -m venv .venv-cad && .venv-cad/bin/pip install build123d    # once
.venv-cad/bin/python tools/mkcase.py                                    # writes build/case/
```

Outputs: `ice-fairy-shell.step`, `ice-fairy-plate.step`, `ice-fairy-case.step` (both, assembled), plus STLs.

## Shape

- **Outside:** 65.8 × 39.6 × 10.3 mm.
- **Console side:** a 1.2 mm plate inside a 0.4 mm rim, so 1.6 mm from the board's face to the case's face. J1 stands
  10.0 mm off the board (from TE's model), so it protrudes 8.4 mm beyond the case.
- **Plate coverage:** the plate covers the board from J1 upward. The 3 mm of bare board below J1 is left open:
  a strip there would be a 56 mm cantilever, since J1 comes within 1.2 mm of the board edge at the USB end.
- **R1 and R2:** they're on the console side, so the plate has a window over each.
- **USB:** the end wall has a 13.5 × 9.5 mm opening centred on the receptacle. It clears a 12.5 × 7.8 mm overmold,
  thicker than most cables.
- **Board mounting:** the board rests on 0.6 mm ledges along its top, bottom and far edges, and the plate clamps it
  there. The USB end has no ledge, because the module overhangs it.
- **Plate retention:** the plate snaps behind four 0.45 mm ridges in the rim. Lift it out with a fingernail at the
  notch on the far end.
- **Back:** engraved "Ice Fairy", a snowflake, and a TOP arrow (the PSX connector is unkeyed). A 14 × 14 mm window
  over the module's USB end gives access to its buttons and LED.

## Printing

- Print the shell back-face down, which puts the engraving on the bed side, and print the plate flat. Neither needs supports.
- Use 0.2 mm layers; the plate is 6 layers.
- The fit is 0.3 mm board-to-wall and 0.15 mm plate-to-shell per side. If the plate is too tight or loose on your
  printer, change `FIT` (and `SNAP` for the click).

## Checked, and not yet checked

- **Checked in CAD:** no part of the case intersects the board, J1 (body and tails), the module and its parts, the
  USB-C receptacle, R1, R2 or the oversize overmold. The STEP files re-import as valid solids.
- **Button window:** it assumes the buttons are within 17 mm of the module's USB end, which is true of the Pico.
  Check it against the Waveshare RP2350-Plus when it arrives.
- **Console fit:** the case adds 1.9 mm around the board's edges, and the bottom edge is already marked "CHECK" in
  `gen_pcb.py` (the console base below the port). Test-fit an empty shell on the console before printing the
  final one.
