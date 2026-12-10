# Bring-up checklist: PSX-PIO rev A

Work top to bottom. Each step says what you should see and what to do if you don't. Don't move on past a
failure: every later step assumes the earlier ones hold. Record results in the log at the end.

**You need:** the boards and parts (`docs/bom.md`), the SCPH-5501 with AV out to a TV or capture device, a
multimeter, the Mac. Optional: a scope (the board's own logic analyzer covers most needs).

**Tools:** the MCP server (`.mcp.json`) with `PSX_LINK=serial:auto`, or the same calls from Python
(`tools/psxpipe`). `tools/test_monitor.py` runs the whole end-to-end suite against the board with
`PSX_LINK=serial:auto`.

---

## 0. Before soldering

- [ ] **PCB:** outline 62.0 × 35.8 mm, USB-leg cutout present, silkscreen reads "TOP ^" on both sides.
- [ ] **Bare-board shorts:** no continuity between neighbouring connector holes, and none between GND and any
      signal hole. GND = PSX pins 1, 5, 16, 19, 34, 35, 50, 53, 68 (all tied together).
- [ ] **Power pins isolated:** PSX pins 17/51 (+3.5 V) and 18/52 (+7.5 V) connect to **nothing** on the board.
- [ ] **Connector fit, unsoldered:** trim the TE 1-1734331-7's side triangles (pcsx-redux wiki), then dry-fit it
      into the console's port. It should seat fully with the board flat against the rear. Check the board's 7 mm
      below the connector centre clears the console's base.
- [ ] **Module:** Waveshare RP2350-Plus, no headers. If the USB-C shell legs stick out below the module, check they
      fall inside the cutout. Note the measurement in `docs/bom.md`.

## 1. Measure the console (no board)

Console on, measuring at its parallel port against pin 1 (GND). Rear view: pin 1 top-left, 34 top-right,
35 bottom-left, 68 bottom-right.

- [ ] **Pins 17 and 51 ≈ +3.5 V, pins 18 and 52 ≈ +7.5 V.** This confirms left/right orientation.
      *If they're swapped, stop: the footprint's mirroring is wrong. Don't plug the board in.*
- [ ] **Pin 2 (/RESET) high, and low while RESET is held.** Confirms top/bottom.
- [ ] **Pin 37 (/IRQ10) idles high, ~3.3–3.5 V:** the console pulls it up. R1 stays unfitted.
      *If it floats (reads ~0 V or wanders), fit R1 (10k, 1206).*
- [ ] **/RESET has a pull-up** (it's high when released): R2 stays unfitted. *If not, fit R2.*
- [ ] **Signal level:** pin 4 (/CS0) idles at ~3.3–3.5 V. *If it's 5 V, stop: the RP2350 is wired directly to the bus.*

## 2. Assemble

- [ ] Solder the module to the **back** (outward side), USB-C at the edge, pin 1 at the USB end. All 40 castellated
      pads plus the three SWD pads are optional (D1–D3 aren't connected).
- [ ] Solder the connector to the **console side**. Its tails come through on the back below the module.
- [ ] **Continuity, connector pin to module pad** (26 signals). Also check each signal against its neighbours
      for shorts.

| ✓ | Signal | GPIO | Module pad | PSX pin |
|---|---|---|---|---|
| [ ] | D3 | GP0 | 1 | 41 |
| [ ] | /IRQ10 | GP1 | 2 | 37 |
| [ ] | /RESET | GP2 | 4 | 2 |
| [ ] | /CS0 | GP3 | 5 | 4 |
| [ ] | A2 | GP4 | 6 | 15 |
| [ ] | A4 | GP5 | 7 | 20 |
| [ ] | A6 | GP6 | 9 | 21 |
| [ ] | A0 | GP7 | 10 | 14 |
| [ ] | A10 | GP8 | 11 | 23 |
| [ ] | A11 | GP9 | 12 | 57 |
| [ ] | A8 | GP10 | 14 | 22 |
| [ ] | A12 | GP11 | 15 | 24 |
| [ ] | A9 | GP12 | 16 | 56 |
| [ ] | A7 | GP13 | 17 | 55 |
| [ ] | A5 | GP14 | 19 | 54 |
| [ ] | A3 | GP15 | 20 | 49 |
| [ ] | A1 | GP16 | 21 | 48 |
| [ ] | D1 | GP17 | 22 | 40 |
| [ ] | /RD | GP18 | 24 | 30 |
| [ ] | D5 | GP19 | 25 | 42 |
| [ ] | D7 | GP20 | 26 | 43 |
| [ ] | /WR0 | GP21 | 27 | 64 |
| [ ] | D6 | GP22 | 29 | 9 |
| [ ] | D4 | GP26 | 31 | 8 |
| [ ] | D2 | GP27 | 32 | 7 |
| [ ] | D0 | GP28 | 34 | 6 |

- [ ] **GND:** module pads 3, 8, 13, 18, 23, 28, 38 to PSX pin 1.

## 3. Flash the firmware (board on USB only, not in the console)

- [ ] Build: `fw/build.sh` (or `psx_build target=firmware`) → `build/fw/psx_pio.uf2` (RP2350: Waveshare
      RP2350-Plus, Pico 2) and `build/fw/psx_pio_rp2040.uf2` (RP2040: a plain Pico or RP2040-Plus; same footprint,
      smaller buffers, see `docs/firmware.md`). Check the chip marking: the two Picos look alike in a drawer.
- [ ] Hold BOOTSEL, plug in USB: an `RP2350` drive (or `RPI-RP2` for an RP2040) appears. Copy the matching UF2
      onto it, or `psx_flash_firmware`, which picks the UF2 from the drive's `INFO_UF2.TXT`.
      *macOS 26 hazard:* the FSKit FAT driver can wedge on the bootloader drive, and a process touching it
      (`ls`, `cp`, Finder) then hangs in the kernel and freezes its terminal. Unplug the board to clear it. Copy
      from a background job, and don't browse the drive.
- [ ] **It enumerates as "PSX-PIO pipe":** `ls /dev/cu.usbmodem*`; `system_profiler SPUSBDataType | grep -A3 PSX-PIO`.
- [ ] **`psx_status`** with `PSX_LINK=serial:auto`: `RP2350 board, firmware 1, protocol 1, 48 pages`
      (`RP2040 board, ... 16 pages` on an RP2040).
- [ ] **Reflash over the link:** `psx_flash_firmware` with the board running, no button. It should reboot into the
      drive by itself and come back.

*Doesn't enumerate:* try another cable/port. Then suspect the overclock: set `SYS_KHZ` to `150000` in
`fw/src/main.c`, rebuild, reflash. If that fixes it, the 250 MHz / 1.20 V setting needs a look.

## 4. In the console, inert

Console **off**. Plug the board in (TOP ^ up), connect USB. No boot image uploaded yet, so the window has no license
header and the console should behave as if the board weren't there.

- [ ] **Power on: the console boots normally** (Sony logo, shell or disc). This is the most important check of
      the day: it proves the board stays off the shared bus.
      *If it doesn't boot, or crashes: unplug at once.* The board is disturbing the bus. Suspects, in order:
      1. A short (recheck step 2).
      2. Data drivers on when they shouldn't be: /CS0 or /RD stuck low on the board's side.
      3. **Turn-off lag:** the read loop keeps driving up to ~40 ns after /RD rises, colliding with the BIOS ROM's
         next fetch. The BIOS reads the window at every boot (the license check), so this shows up even with an
         empty window. Fix: firmware path C (`docs/firmware.md` 1.1: core computes, PIO gates the drivers).
- [ ] `psx_status`: `console: running`. Press RESET on the console: `psx_board_events` shows the console
      state going off → running.

## 5. Watch the boot hook on the logic analyzer

- [ ] **`psx_capture trigger=cs0 reset=true check_boot=''`** (empty window). Expect a burst of reads in the
      `0x0080–0x00AF` range (the BIOS's pre-boot ID check), reading `00`. Read strobes should be **~118 ns** (BIOS
      timing). Open the VCD (`build/captures/`) in a waveform viewer if anything looks odd.
- [ ] Upload a boot image without running it: `psx_boot_monitor` (it fails at the monitor step if anything's
      wrong; that's fine here), then **`psx_capture trigger=cs0 reset=true`** (default `check_boot` is stage0.bin).
      **Expect "boot image check: N/N reads served correctly"**: the license string, the entry pointer, then
      stage 0's own instruction fetches.

*Mismatches:*
- **Wrong bits, always the same ones:** a wiring/continuity fault on that data or address line (step 2).
- **Random mismatches, mostly early in each strobe:** the read loop is too slow. Raise `SYS_KHZ` to `300000` with
  `VREG_VOLTAGE_1_30`, or move to path C.
- **Reads correct but no stage 0 fetches:** the license compare failed; check `0x0084–0x00AF` in the capture.

## 6. Stage 0 and the monitor

- [ ] **`psx_boot_monitor`** → `monitor up at 0x8000c160..` and TTY `monitor: up`.
- [ ] `psx_board_events`: `stage 0 started`, page requests for `0xB0070000`/`0xB0070001`, `stage 0 done`,
      `monitor up`.

*Stops early (read `psx_board_events`):*
- **No `stage 0 started`:** the hook didn't run, or the EVENT write didn't arrive. Capture with `trigger=cs0`
  and check that writes to `0x0F10` appear. *Writes missing or garbled:* the PIO samples too early or late in the
  strobe (`bus.c`, `start_write_capture`, delay and divider).
- **`started` but stuck on page requests:** page mapping or the STATUS readback; check `page_mapped` reads in a
  capture.
- **`stage 0 done` but no `monitor up`:** the COP0 breakpoint didn't fire on the real R3000, or the monitor
  crashed on entry. Check DCIC `0xE1800000` in `psx/stage0/stage0.c` against psx-spx, then try a stage 0 variant
  that jumps to the monitor directly (losing the kernel), to separate the two causes.

## 7. Run code

- [ ] **`psx_run build/psx/hello.exe`:** four printf lines, then `stopped: break instruction`.
- [ ] **`psx_regs`**, **`psx_peek 0x80010000 32`**: sane values.
- [ ] **`psx_screenshot 0 0 192 64`:** red, green and blue squares.
- [ ] **`psx_continue`:** `continued after the break; counter = 1234`, then `crash ... address error (store)`,
      `bad address: 00000001`.
- [ ] **`psx_run build/psx/demo.exe`:** the bouncing square is on the TV. **`psx_halt`** freezes it,
      **`psx_continue`** resumes it.
- [ ] **Full suite:** `PSX_LINK=serial:auto .venv/bin/python tools/test_monitor.py` → `ALL PASSED`.

*TTY works but halt doesn't:* IRQ10 isn't reaching the CPU. Check /IRQ10 on a capture while sending
`psx_halt` (it should go low), and the step 1 pull-up result.

## 8. Margins (once everything works)

- [ ] **Reset loop:** 20 × `psx_reset`, every one reaching `monitor up`.
- [ ] **Throughput:** time `psx_run` on a large EXE and work out the transfer rate. Expect USB-bound, ~0.8–1.0 MB/s.
- [ ] **Read margin:** `psx_capture` strobe widths. If the monitor later shortens EXP1 timing (read delay 2,
      ~80 ns), repeat the boot-image check at that setting.
- [ ] **Write margin:** the shortest write delay that still captures correctly, to fill in `STATUS.min_write_delay`.
- [ ] `psx_board_events` shows no `OVERFLOW` during a long TTY-heavy run.

---

## Log

- 2026-12-10: rev A populated with a plain Pico (RP2040) by mistake. Dual-target firmware added. Step 3 passes on
  the RP2040: enumerates, HELLO = RP2040 / fw 1 / proto 1 / 16 pages, STATUS magic `PIPE`, 4096-sample capture
  OK (bus pins low, GP24 = VBUS high, as expected off-console).
- 2026-12-10: the console that arrived is an SCPH-9001, which has no parallel port. Steps 1 and 4 onward wait
  for an SCPH-1001 to 7501. Meanwhile the boot disc is finished in Redux (`docs/disc.md`). Things to check on
  real hardware, beyond these steps:
  - **Perfect Math Class (SELECT):** GTE exam checksum. Redux gives `1D213B5F`; any difference is in the TTY lines.
  - **Bounce the Square (SELECT):** squares at 60 fps. Redux gives 1373 of 16 px, opaque, CPU-bound; real GPU
    numbers are the point.
  - **Freeze the Frogs:** the memory card write delay (a guess) and the SPU upload.
  - **Reboot:** Restart (a software jump, not a reset line) and the BIOS menu on the console's own BIOS.
  - **Console Report:** real SCEx counters, the CD controller date and the board identity.

| Step | Date | Result | Notes |
|---|---|---|---|
| 0 | | | |
| 1 | | | 17/51: ___ V  18/52: ___ V  /IRQ10 pull-up: ___  /RESET pull-up: ___ |
| 2 | | | |
| 3 | | | |
| 4 | | | |
| 5 | | | read strobe: ___ ns  boot check: ___/___ |
| 6 | | | |
| 7 | | | |
| 8 | | | throughput: ___ MB/s  min write delay: ___ |
