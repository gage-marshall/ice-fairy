# Disc images

`tools/disc/` builds bootable BIN/CUE images and custom boot logos. Both tools run on the system `python3`, which has numpy and Pillow.

```
python3 tools/disc/gltf2tmd.py model.gltf build/disc/logo.tmd --yaw 180 --iso --preview build/disc/logo.png
python3 tools/disc/mkdisc.py build/disc/game.bin --exe build/psx/demo.exe     # default logo: assets/logo/cirno.tmd
python3 tools/disc/mkdisc.py build/disc/game.bin --exe build/psx/demo.exe --tmd build/disc/logo.tmd --credits logo_credits.txt
emu/pcsx-redux/pcsx-redux -bios ~/scph5501/build/scph5501.bin -iso build/disc/game.cue -no-fastboot -interpreter -run
```

## mkdisc.py
- **Sector 4:** the license text. The default first line is Sony's exact 64-byte string, then the MIT license (Copyright gage-marshall; the root LICENSE up to its `---`, since the "Not covered" notes after it only point at repo paths), then any `--credits` files. Everything must fit in 2,048 bytes; the Cirno build with Bad Apple uses 1,883.
- **Sectors 5–11:** the TMD logo. The default is `assets/logo/cirno.tmd`, the isometric Cirno; its credits (`assets/credits/cirno.txt`) are added to sector 4 automatically. `--tmd none` leaves the sectors empty.
- **Filesystem:** ISO 9660 with everything in the root (40 entries at most), plus SYSTEM.CNF and the EXE.
- **Layout:** the directory is sorted, but files sit on the disc in this order: SYSTEM.CNF and the EXE right after the root directory (sectors 21 and 22, as on retail discs), then plain files, then XA streams. A real drive seeks unreliably near the end of a disc; Sony's developer guide says to avoid the last three minutes. With MAIN.EXE alphabetically behind Bad Apple's stream, in the last minute of a 7-minute CD-R, a SCPH-5501 failed every seek to it and fell to the shell; with the boot files first, the same files work.
- **No padding by default.** `--pad-to SECTORS` adds a DUMMY.BIN last on the disc, the way Spyro 2 pads with SPYRO2.TRD. On the SCPH-5501, both 50-minute burns padded with one sector repeated failed at spin-up, before the drive read anything, so the build does not use it. Why is open: the length, the repeated sector, or those two blanks.
- **Burning:** `cdrdao write --device 1 --speed 4 --driver generic-mmc -n build/disc/perfect.cue` on the Samsung SN-208DN (`generic-mmc-raw` fails at lead-in). macOS mounts the finished disc: `diskutil unmountDisk` before reading it back or ejecting.
- **Sector format:** Mode 2 Form 1 with EDC/ECC. Verified with `tools/disc/edccheck.sh <bin>` against PCSX-Redux's independent iec-60908b code. Every sector regenerates byte for byte and passes its EDC check, and with 2 bytes corrupted per sector the ECC repairs all of them (174/174 on the Cirno disc).

## gltf2tmd.py
It targets what the shell's loader accepts (`intro_unpack_model`):
- flat triangles (type 0x20) only
- at most 600 faces and 14,336 bytes
- one object

The camera is fixed. Every target shell (v2.x–v4.x) draws the logo from one camera for the whole scene: rotation (0x104, −0x1E, 0), translation (0, −0x154, 0x1700), read from the BIOS image at 0x600C4. The fly-in camera exists only in v1.x. Because the camera never moves, the converter can work from the exact final frame.

The pipeline:
1. Flatten the node tree.
2. Give each triangle its most common opaque texel, dropping triangles that are entirely alpha-masked.
3. Give open double-sided meshes a back side.
4. Weld vertices.
5. Fit the model to the frame of Sony's logo. With `--iso`, it turns the model to an isometric angle (yaw −45°, pitch 35.26°). It also pre-warps the model: scaling each vertex's view x and y by z/z0 cancels the GTE's perspective divide, so the shell renders a true orthographic projection.
6. Drop faces the camera can't see. A 640×480 z-buffer render keeps only faces that win at least one pixel; for Cirno that's 368–407 of 1,406.
7. Simplify with quadric edge collapse, protecting colour boundaries and plane edges, if the result still doesn't fit the byte budget.
8. Fix draw order (below).
9. Share normals within 4°.

**Draw order.** The shell sorts by average Z into a 1,024-entry ordering table: `otz = (0x155·ΣSZ >> 12) >> 2`. Within a bucket, the face that comes earlier in the TMD ends up on top. Large faces that overlap get sorted wrongly; this was the missing left eye (hair drawn over it) and the underskirt showing through the skirt. The fix uses the fact that a vertex can slide along its view ray without changing the picture:
- `occlusions` finds every pair where face A is visible over face B.
- `solve_depths` moves the vertices so that ΣSZ(A) is below ΣSZ(B).
- The TMD is written sorted by ΣSZ, so ties within a bucket also resolve correctly.
- Where faces interpenetrate, no depths can work, so the bigger face is split at its longest on-screen edge. Its neighbour is split too, to avoid a T-junction.

The result is checked against an exact emulation of the shell's ordering table and the GPU's draw order. The Cirno build has 0 wrong pixels.

Calibration:
- **Lighting:** the shell lights the model in model space: from above, from +Z, and from −X, over a 40% ambient. Depth cueing fades the model in from black, so the real final frame is darker than the preview.
- **Colour:** the `--gain 0.8` default keeps the final frame from washing out.
- **Preview:** renders the shell's final frame with its camera, culling, ordering table and draw order. It does not model fog.

Compatibility of a custom logo and text: US/EU fats v2.x–v4.1 and the US PS one. The EU PS one and all Japanese shells compare the logo byte for byte; see the decompile's `shell/disccheck.c`.

## Test asset
Cirno fumo, low poly, by "Embur": CC BY-NC, a fan work of the Touhou Project. Downloaded locally, not in the repo. It is non-commercial only. Credits for the model and the Touhou Project are in `assets/credits/cirno.txt` and go into sector 4. The default logo was made with `gltf2tmd.py model.gltf assets/logo/cirno.tmd --yaw 180 --iso`. Blockbench exports face −Z, hence `--yaw 180`. The source model stays out of the repo; the converted TMD carries the attribution.

## Cirno's Perfect Boot Disc
`psx/build.sh` builds the demo disc `build/disc/perfect.bin`: the menu (`psx/menu/`) as MAIN.EXE, with the default logo.
- **`gpu.c`:** a small runtime that needs no BIOS once it's running.
  - 320×240, double-buffered, with primitives sent as a DMA linked list.
  - Interrupts are masked, and VSync is polled from I_STAT.
  - Text is drawn as textured Gouraud quads, so it can be scaled, given gradients, blended additively and rotated.
- **`pad.c`:** the port-1 pad, polled directly over SIO0.
- **The font:** our own, drawn as ASCII art in `tools/mkfont.py`, which also generates the sine table. Codes 0x80 and up are symbols: ⑨, ✕, ○, □, △, snowflake, arrows.
- **Wiring an option:** fill in the `run` function of its entry in `items[]` (`psx/menu/main.c`). An entry with no function opens the "not wired up yet" panel.
- **Read the License:** `license.c` reads sector 4 of the disc it's running from. It undoes the file's own hard wrapping (a line of 60 or more characters runs into the next one, and runs of spaces collapse, so Sony's padded string reads as a sentence), wraps the text to the panel, tints the opening joke and the headings, and scrolls smoothly with ↕ and L1/R1. Test builds can open an item at boot with `-DAUTORUN=<index>`, since synthetic key presses in Redux are unreliable.
- **Perfect Math Class:** `mathclass.c` with `gte.s`. Cirno teaches arithmetic and gives an answer to each problem; so does the GTE, using one real command per operation: MVMVA (identity rotation plus TR) adds, GPF and SQR multiply, AVSZ3 averages, and RTPS's perspective divide divides. You pick who's right: ✕ Cirno, ○ GTE, △ both, □ neither. Then the GTE shows its work (the command, MAC and IR or OTZ or SX2, and FLAG decoded). Ten problems, then a report card, where 9 out of 10 is "⑨ out of 10! The perfect score!"
  - **The GTE's real quirks become the jokes:** IR registers saturate at 16 bits (200 × 200 = 32767). AVSZ3's one third is ZSF3 = 0x555, a hair under, so the average of 3, 3 and 3 is 2. The divider multiplies by a 17-bit reciprocal estimate, so 9 / 3 = 2 but −9 / 3 = −3. Dividing by zero gives 0x1FFFF and a flag, so 9 / 0 = 17. SX2 clamps at 1023.
  - **GTE exam (SELECT):** 26 fixed edge cases. Every register read (answer, MAC or SZ3, FLAG) goes to the TTY, plus an FNV-1a checksum over all of them. Redux gives **1D213B5F**. Running it on real silicon (or another emulator) is a one-number accuracy comparison, and the TTY lines point at any case that differs. Every quiz problem is logged the same way.
  - `gte.s` spells the coprocessor instructions as literal `.word`s with the mnemonic in a comment. The 2.11 assembler has no GTE mnemonics, and it silently mis-evaluates shifted `.word` expressions (`0x48800000 | 4<<16 | 9<<11` assembled as `0x20004000`). `VZ0` is a signed 16-bit register, so divisors above 32767 go negative.
  - `-DMATH_TEST` answers "both" to everything (score 4/10 in the logged run), then runs the exam.
- **Freeze the Frogs:** `frogs.c`, an original game. Frogs ride lily pads drifting across six lanes and hop lane by lane towards the shore, where Cirno stands. ✕ fires an ice shot. A hit freezes the frog into a block that slides back up the pond and freezes every frog it touches; each link of the chain scores double the last (10, 20, 40, up to 1280, ×5 for a golden frog). Frozen frogs charge the Perfect Freeze meter, and □ freezes the whole pond when it's full. Every 12 frogs is a level (9 is "the strongest"), with faster pads, quicker hops and more frogs. Three frogs ashore ends the game. Everything is drawn with primitives (`tri`, `tri_grad` and `ellipse` were added to `gpu.c`), with no sprites.
  - **Sound:** `tools/mkfrogs.py` synthesizes eight effects (shot, freeze chime, shatter, croak, splash, level up, Perfect Freeze, game over) and encodes them as SPU ADPCM: 60 KB, 20–35 dB SNR decoded back, with `--wav <dir>` to listen. `spu.c` uploads them over DMA4 to SPU RAM `0x1010` and plays them round-robin on voices 0–15, panned by screen position. Chains repitch the freeze chime up two semitones per link. Each sample ends on a silent block flagged "end", and the release is instant, so a one-shot never runs on.
  - **Save:** the best score goes to memory card 1 as a real one-block save. `save.c` handles the directory entry (`BACIRNO-FROGS`, with its checksum), a title frame (Shift-JIS "Cirno - Freeze the Frogs!", icon CLUT), a 16×16 frog icon, and a data frame (`FROG`, best, level, best chain, games), over `mc_write` in `pad.c`. It shows up in the BIOS memory card manager (Reboot → BIOS menu). It loads at the title screen and saves at game over when there's a new record. Verified by parsing Redux's `memcard1.mcd`, and the next run read the best score back.
  - `-DFROGS_TEST` plays by itself: it chases the lowest frog and fires for 40 s, then lets the frogs win, so a run covers play, game over and the save.
- **Bounce the Square:** `bounce.c`. One 44 px square with a ⑨ bounces around like a screensaver logo, and an exact corner hit gets a banner, a flash and confetti. Its start, (40, 32) moving 1.25 px a frame diagonally, puts the first corner at frame 1072 (about 18 s): in unfolded coordinates x0 + 20t = 4416a and y0 + 20t = 3136b, and a = 5, b = 7 is the smallest solution. Then it becomes a GPU benchmark:
  - Controls: ✕ adds squares (hold to accelerate), □ removes, △ cycles the blend mode (opaque, half, add, subtract, quarter), ↕ sets the size (4 to 64 px).
  - SELECT ramps the count until a frame misses, then steps one square at a time with 20 clean frames each, and reports the most squares at 60 fps on screen and over TTY (`bounce: N squares of S px at 60 fps, blend B (cpu C%, gpu G% of a frame)`).
  - `gpu.c` times every frame with root counter 1 on hblank (`frame_cpu_lines`, `frame_gpu_lines`; 263 lines = one frame), so the HUD shows whether the CPU or the GPU gave out. The cap is 2000 squares, at 9 packet words each.
  - Redux draws for free, so its result is the CPU's: 1373 squares of 16 px, opaque, with the CPU at 93% and the GPU at 2%. Caching each square's middle colour at bounce time took it from 702. On real hardware, larger sizes and blending should make the GPU the limit.
  - `-DBOUNCE_BENCH` starts the ramp by itself at frame 30, for test builds.
- **Reboot:** `reboot.c`, with two choices. Before either one hands over, the CD is paused, its interrupt flags are acknowledged and the SPU is silenced, because a jump doesn't reset the hardware the way the reset line does.
  - **Restart** fades to white ("brb") and calls `cpu_reset` (`psx/lib/bios.s`), which sets SR to 0 and jumps to `0xBFC00000`. The whole BIOS runs again: kernel, intro, logo, then this disc. Verified in Redux: a full second boot to the menu.
  - **BIOS menu** runs the BIOS's own shell the way the BIOS does at boot, on any consumer BIOS from v1.0 to v4.5. `psx/menu/shelltab.h` has one row per shell. `tools/disc/shelltab.py` generates it from the decompile (`~/scph5501`: the ROMs, configure.py's BIOS-to-shell map, each shell's symbols), and the disc build uses the committed header. Each row gives the shell's ROM source and copy size (`0xBFC18000`/`0x67FF0`, or `0xBFC80000`/`0x4DFF0` on the 1 MB SCPH-5903), the offset of `shell_main`'s first `jal cdp_check_disc_status`, the jal expected there, and for v4.x the offset of the decompressor's final `j 0x80030000`.
    - **Matching:** a ROM is recognised by its kernel date (ROM `0x100`), a sum of the 16 words at `0x7FF30`, and the patch site itself (the jal, or the v4.x jump) really being in ROM where the row says. The generator checks that every ROM's first matching row is its own. The SCPH-5000 and SCPH-5903 share date and version area, and rows that read past 512 KB come first. An unknown ROM gets "Not a BIOS I know. Restart works." and nothing is copied.
    - **Patching:** `bios_shell(row)` (`psx/lib/bios.s`, written in assembly because the copy lands on our .bss) copies the shell to `0x80030000`. A plain shell gets its disc check patched to `li v0, -1` at once, which in every `shell_main` variant sends it to its menu. A v4.x shell is stored compressed: its decompressor's last jump is pointed at `shell_hook`, which checks and patches the unpacked shell, flushes the cache and enters it. The shell runs with our boot-time interrupt mask restored.
    - **After the menu:** the shell's CD poll finds a licensed disc and exits within moments, and we `cpu_reset` to boot it. In practice it's a disc swap: open the lid, change discs, and closing it boots the new one with no power cycle.
    - **Tested in Redux** by booting this disc under each BIOS and picking the option automatically. v3.0 A, v4.1 A (packed), v4.5 A PS one (packed) and v2.0 A open the menu, then boot this disc again. v1.0 J, v2.2 J and the SCPH-5903 open the menu and stay there, because the Japanese shells won't boot a US disc. Redux loads only 512 KB of a BIOS, so its SCPH-5903 falls back to the v2.2 J row; the `0xBFC80000` row is only exercised on a real 5903. Redux logs one `VSync: timeout` at the handoff, before the shell's `ResetCallback` re-enables vblank. It's harmless.
  - `-DREBOOT_TEST=<0|1>` picks an option by itself, for test builds.
- **Console Report:** `report.c` probes the hardware directly, and rows appear as each probe finishes.
  - **Software:** the BIOS version string (0xBFC7FF32), kernel date and ID.
  - **CD drive:** controller firmware date and version (19h,20h), looked up in psx-spx's table to give the board revision; the drive's region (22h), switches (21h) and chip names (23h–25h).
  - **SCEx:** the boot-time counters (19h,05h; read once and kept, since the first 19h,04h erases them); GetID's licensed flag and region; a live sample (seek to the disc start, 19h,04h, 1.5 s, 19h,05h), which △ repeats. This is the readout for checking a burned disc's wobble.
  - **Hardware:** the 2 MB/8 MB RAM mirror test, GPU version (GP1(10h) index 7), and measured video (hblanks per frame from timer 1, refresh from timer 2).
  - **Ports:** pad IDs, memory card format and used blocks, and the parallel port (our board's `PIPE` magic, a cheat cart's ROM header, or nothing).
  - **Verdict:** names the model family, and flags a BIOS that disagrees with the board (a ROM swap, your flash carrier, or an emulator).
  - **In Redux:** SCEx 1 of 1 at boot, live 1 read and 0 valid, GetID "PCSX", controller 99/02/01 vC3 against the 5501's v3.0 BIOS, so it reports a mismatch. Real values need hardware.
- **newscc quirk:** it has no string-literal concatenation, so write symbol escapes inline (`"1 + 1 = \200"`). Write apostrophes in strings as `\047`, because its preprocessor loses track of quotes otherwise.

### Bad Apple!!
Encoding (takes about 20 seconds):
```
cc -O2 -o build/disc/xaenc tools/disc/xaenc.c
python3 tools/disc/mkstr.py ~/Downloads/videoplayback build/disc/badapple/badapple
sh psx/build.sh      # puts BADAPPLE.STR/.IDX and the credits on perfect.bin if the stream exists
```
- **Stream layout:** 2x speed. Of every 8 sectors, 7 are video data (Form 1) and 1 is XA ADPCM audio (Form 2, 37.8 kHz stereo). The CD controller plays the audio straight into the SPU (`tools/disc/xaenc.c`, 31 dB SNR against the source).
- **Video:** 320×240 with 8 grey levels. Each frame is a run list against the previous frame, with a keyframe every 90 frames so a lost sector heals. Average 2.8 KB, peak 10.8 KB, about 82 KB/s, against roughly 268 KB/s available.
- **Placement:** each frame sits as late as possible before its deadline, so the player's 128-sector ring never overflows. Unused data sectors are padding.
- **Clock:** the CD's read position. The player counts data sectors, turns that into a stream sector (7 data, 1 audio), and shows frame `(sector - preroll - latency) / 5`. Video can't drift from the audio. In Redux, frame 2700 (90 s) arrived at VSync 5348 (89.4 s) with 0 CD errors.
- **Lost sectors:** every data sector starts with its own index (`0xBA000000 | index`), so the player files sectors into ring slots by index and takes the clock from the highest index seen. A frame missing a sector is skipped, and the picture holds until the next keyframe (at most 3 s). Before this, one dropped sector shifted every later sector by one slot and the rest of the video decoded as garbage. Tested with a build that drops 1 sector in 3001: the picture froze briefly and recovered at each drop, with timing unchanged.
- **Player:** `psx/menu/badapple.c`, with `cd.c` (polled, no BIOS). The decoder services the CD every 128 runs, and the GPU waits call it through `gpu_idle`, so no sector is missed.
- **Tuning:** `LATENCY` in `mkstr.py` (12 sectors, 80 ms) sets the audio/video offset. Tune it by ear.
