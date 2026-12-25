# The PSX-PIO SDK

A small library for writing PlayStation programs and running them through the board: edit, rebuild, and the
program is on the TV about a second later, with its `printf` in your terminal.

## Quick start

```
tools/psxapp.py new mygame          # psx/apps/mygame/main.c, from the template: a GTE-lit spinning cube
tools/psxapp.py run mygame          # build the SDK and the app, stream it to the console, show its output
tools/psxapp.py run mygame --shot build/screenshots/mygame.png    # ...then halt, screenshot, carry on
```

- **Link:** `PSX_LINK` picks the console: `serial:auto` (default, the board) or `tcp:localhost:6698` (the
  PCSX-Redux shim).
- **Already running the psx MCP server?** It holds the board's serial port after its first tool call. Either
  use `psx_run build/psx/mygame.exe`, or reconnect the server (`/mcp`) before using `psxapp.py`.
- **Full build:** `psx/build.sh` builds every app along with the menu and the disc.

## Layout

| Path | What |
|---|---|
| `psx/sdk/` | the library: `psx.h` (include this), `gpu`, `gte`, `spu`, `pad`, `cd`, `mat`, `sys`, `build.sh` |
| `psx/apps/NAME/` | an app: every `.c` and `.s` in it, plus an optional `assets.py` |
| `build/psx/libpsx.a` | the library (apps link only the objects they use) |
| `build/psx/NAME.exe` | the app, a PS-X EXE at `0x80010000` |
| `build/psx/gen/NAME/assets.h` | what `assets.py` wrote, if the app has one |

`assets.py out.h` runs before the app is compiled. Use it to generate meshes, samples and tables as C
arrays; `psx/apps/iceknot/assets.py` makes three torus-knot meshes, two synthesized instruments (encoded as
SPU ADPCM with `tools/mkfrogs.py`'s encoder) and a song.

## The API, by header

All of it is polled: no interrupts, no BIOS after start-up except `printf`.

- **`gpu.h`:** 320×240 NTSC, double buffered, primitives in a DMA linked list.
  - **Frames:** `gpu_init`, `frame_begin(clear)`, `frame_end`. `frame_cpu_lines` and `frame_gpu_lines` time
    the last frame in scanlines (263 = one frame), `frame_flip_lines` the time between frames shown.
  - **Pipelining:** `gpu_pipeline(1)` lets the GPU draw one frame while the CPU builds the next; each frame
    gets half the 256 KB packet buffer. Anything a list points into (an ordering table) needs two copies,
    alternated by `frame_count & 1`.
  - **Ordering tables:** `ot_clear` (by DMA channel 6), `prim_ot(ot, z, words)`, `ot_draw`. Bucket
    `n-1` is drawn first: put far things at high z.
  - **Primitives:** `prim(words)` for your own, or `rect`, `rect_vgrad`, `tri_grad`, `quad_grad`,
    `ellipse`, `sprite4`, with blend modes `BLEND_HALF`, `BLEND_ADD`, `BLEND_SUB`, `BLEND_QUART`.
  - **Text:** `text`, `text_wave`, `text_outline`, `glyph_quad`, the font's own glyphs (`CH_CROSS`...).
  - **Maths:** `isin`/`icos` (256ths of a turn), `rnd`, `lerp_rgb`, `upload` to VRAM.
- **`gte.h`:** the GTE, for 3D.
  - **Setup:** `gte_on`, `gte_set_screen(160 << 16, 120 << 16, h)`, `gte_set_bk` (ambient).
  - **Matrices** (`mat.c`, 1.0 = 4096, angles in 1024ths of a turn): `mat_rotate`, `mat_mul`,
    `gte_matrix(m, tx, ty, tz)`, `gte_lights(dir, col, m)` (three lights that stay put while the object
    turns), `isin1k`/`icos1k`.
  - **Batches:** `gte_rtpt(v, sxy, sz, n)` projects n vertices, three per command; `gte_ncct(nrm, rgb, n,
    0x30000000 | colour)` lights n normals and writes finished gouraud-triangle colour words.
  - **Vertices:** two words each, `VXY(x, y)` and z; `SX`/`SY` take a screen position apart.
- **`spu.h`:** `spu_init`, `spu_upload` (ADPCM to SPU RAM by DMA; start past `0x1010`, the capture
  buffers), `spu_play` (returns the voice), `spu_reverb(spu_hall, SPU_HALL_SIZE, vol)`,
  `spu_reverb_voice`.
- **`pad.h`:** `pad_init`, `pad_poll` once a frame, `pad_held`, `pad_pressed` (new presses plus
  auto-repeat for the d-pad), `mc_read`/`mc_write` for memory cards.
- **`cd.h`:** `cd_read`, `cd_find` (root directory), XA streaming (`cd_stream_start`, `cd_stream_poll`).
- **`sys.h`:** `printf` (to the host's terminal under the monitor), `HBLANKS()` (15734 a second, for timing
  that does not follow the frame rate), `monitor_present`.

## Debugging

- **Halting:** under the monitor, `gpu_init` keeps the monitor's interrupt (IRQ10) enabled, so the host can
  halt any SDK program, screenshot it, read memory and carry on. Booted from a disc, it masks everything.
- **Crashes and `break`:** the monitor stops the program and reports its registers; `main` returning is
  a `break` too.
- **Timing:** draw `frame_cpu_lines` and `frame_gpu_lines` on screen, as Ice Knot does.

## Things the hardware taught us

- **Data the GPU reads must stay put until it is drawn.** With pipelining, that is the whole next frame.
- **`GPUSTAT` bit 26 ("ready for a command") also comes on between the primitives of a running list DMA.**
  Wait for `D2_CHCR` bit 24 to clear before writing GP0 yourself (the monitor's screenshots do).
- **Time music and animation by `HBLANKS()`, not by frames**: Ice Knot's song ran at double speed when the
  demo went from 30 to 60 fps.
- **The emulator is not the console.** PCSX-Redux draws for free and never runs the page store dry; check
  frame times and anything timing-related on hardware.
- **Disc layout matters** (`docs/disc.md`): boot files at the hub, nothing in the last minutes of a disc.

## Examples

- `psx/apps/hello_cube`: the template, about 100 lines.
- `psx/apps/iceknot`: Ice Knot, 768-vertex morphing torus knots at 60 fps, with music and reverb.
- `psx/menu`: Cirno's Perfect Boot Disc, the SDK's first user: CD streaming, memory cards, a game.
