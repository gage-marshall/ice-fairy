# Bill of Materials: PSX-PIO rev A

Board: 62.0 × 35.8 mm, 2 layers, 1.6 mm, any finish. Fab files: `build/psx-pio-gerbers.zip` (`tools/build.sh`).
Machine-readable BOM: `build/bom.csv` (generated from the schematic).

| Ref | Qty | Part | Fit | Notes |
|---|---|---|---|---|
| J1 | 1 | **TE Connectivity 1-1734331-7**: CHAMP .050 Series I receptacle, vertical, 68 pos, 1.27 mm, through-hole, board locks | yes | Digi-Key 1864036. Trim the side triangles to fit the console |
| A1 | 1 | **Waveshare RP2350-Plus** (RP2350A, Pico 2 pinout, USB-C, castellated) | yes | Buy the **no-header** version. 4 MB flash is plenty |
| R1, R2 | 2 | 10 kΩ, 1206 | **no (DNP)** | Pull-ups on /IRQ10 (R1) and /RESET (R2), only if the console lacks them |
| — | 1 | PCB, rev A | — | |

## Why these parts

### J1: TE 1-1734331-7

- The PSX parallel port (CN103) is a proprietary 68-pin, 1.27 mm connector, loosely based on the 68-pin SCSI family.
  The original part (sold by phenommod.com) has been out of stock for a long time.
- The pcsx-redux wiki ("PIO port replacement") names 1-1734331-7 as the near-match cart plug: with the triangles at
  its ends trimmed (Dremel), it mates with the console.
- Through-hole, 1.27 mm pitch: within the hand-assembly rules (0603 / 1 mm minimum). The footprint is built from TE
  drawing C-1734331 rev B2. **Pads are numbered by PSX pin, not TE position** (mating mirrors left/right).
  PSX pin 1 is top-right on the board's console side, and matches the console photo.
- The PSX connector is not keyed. The board is marked "TOP ^" on both sides.
- 3D model: TE's STEP, placed with a +10 mm Z offset (its origin is the mating face). It's TE's file, so it isn't in
  the repository: download the STEP for 1-1734331-7 from TE's product page and save it as
  `hw/lib/3d/TE_1-1734331-7.step`. KiCad renders the board without it.

### A1: Waveshare RP2350-Plus

- **Why an RP2350:** PIO state machines plus fast GPIO serve the EXP1 bus (118 ns read window at BIOS timing) in
  firmware. No FPGA, no CPLD.
- **Why a module, not the bare chip:** the RP2350's QFN package is 0.4 mm pitch, below the hand-assembly floor.
- **Why this module:** castellated 2.54 mm pads (surface-mount by iron), USB-C on board, and the Pico 2 pinout
  (confirmed against Waveshare's pinout image).
- **Why RP2350A (26 GPIO) is enough:** 8 data + 13 address (an 8 KB window, mirrored) + /CS0, /RD, /WR0, /IRQ10,
  /RESET = 26. Every GPIO is used. Bulk data is paged through the window, and full-speed USB (~1 MB/s), not the bus,
  is the throughput limit anyway.
- The module's USB-C shell legs get a board cutout. Its position is estimated from the pinout image; check with
  calipers.
- Footprint: `psx-pio:Waveshare_RP2350-Plus_SMD_HandSolder` (KiCad's Pico hand-solder footprint, silkscreen stripped,
  micro-USB peg holes replaced by the cutout). Mounted on the **back** (outward side), USB-C at the board's right
  edge as seen from the console side.

### R1, R2: pull-up pads (not fitted)

- /IRQ10 and /RESET are open-drain. The console almost certainly pulls both up itself (/RESET from its reset circuit;
  /IRQ10 is shared with the light-gun pin on the controller ports).
- The pads are insurance, so they're **1206** (two parts only). Fit them only if measurement shows a line floating.
  They sit on the console side.

## Deliberately left out

| Left out | Why |
|---|---|
| Series resistors on the bus | Owner's call: trust the RP2350's I/O. One user, no misuse protection needed |
| Level shifters / bus buffers | The bus is ~3.3–3.5 V. The planned part (SN74LVC16T245) is not stocked in the US |
| Test points | Every bus signal is exposed on the module's 2.54 mm castellation tabs and on the connector tails, both on the outward side |
| CD-controller emulation signals (/CS5, /IRQ2, SBEN, I²S) | Out of scope: the goal is new software and ports, not unmodified games. Pin 5 (SBEN) is tied to GND, its safe state |
| A13–A23, D8–D15, DMA5, SYSCK | Not needed for an 8-bit paged window. 16-bit would need 8 more GPIO for no gain at USB full speed |
