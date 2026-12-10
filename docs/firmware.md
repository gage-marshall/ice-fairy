# Firmware Plan

Three programs, one protocol:

```
 Mac ── host daemon (MCP tools) ──USB CDC── RP2350 firmware ──EXP1 bus── PSX monitor ── user EXE
```

| Piece | Runs on | Job |
|---|---|---|
| **Bus firmware** | RP2350 (Waveshare RP2350-Plus) | Serve EXP1 reads, capture EXP1 writes, own /RESET and /IRQ10, talk USB |
| **Monitor** | PSX | Boot hook, takeover, EXE loader, TTY, debugger, VRAM snapshots, crash reports |
| **Host daemon** | Mac | Build with the toolchain, deploy, expose MCP tools to the agent |

Hardware facts it is built on: see `design.md` (GPIO map, `ADDR_BITS`, window = A0–A12 = 8 KB mirrored across
the 512 KB EXP1 region, 8-bit data bus).

---

## Scope: what the pipe is for

**Goal:** develop new retail-style games, and port software from other platforms (including operating systems) to the
PSX. The end product is a **bootable disc image** that runs in an emulator or on hardware. Running unmodified commercial
games (CD-controller emulation, PSIO-style) is **out of scope**: the board stays a dumb pipe, and rev A is unchanged.

- **Develop against the real disc image.** The host builds the bootable image every iteration and serves it **by
  LBA**. Software reads data through a thin storage layer with two backends: *pipe* (development, through the board)
  and *CD* (release, libcd/BIOS). Same layout, same sectors, same image; only the transport differs. The same image
  runs in emulators.
- **Boot from the served image.** The monitor can boot the image the way the BIOS would (read `SYSTEM.CNF`, load the
  boot EXE), so the real boot path is exercised on every deploy.
- **The protocol is the API, not the monitor.** The window protocol (section 2) is specified at register level so
  any code can drive it with a small driver: a game library, an OS block/console driver, or the monitor. An OS that
  takes over the vectors and interrupts drops the monitor and keeps the pipe.
- **Channels over the one pipe:**
  | Channel | Direction | Use |
  |---|---|---|
  | block | read + write, by LBA, against an image on the Mac | game data, an OS's disk |
  | console | both ways | printf / TTY / an OS serial console |
  | bulk | both ways | EXEs, memory dumps, VRAM snapshots |
  | control | board → PSX | reset; IRQ10 doorbell ("host has something for you"), optional for the driver |
- Real hardware boots a burned disc only with a modchip or swap trick. Emulators don't care, and during development
  the monitor boots the served image anyway.

---

## 1. Bus firmware (RP2350)

### 1.1 Read path: the hard part

Budget: at the BIOS's EXP1 timing (`0x0013243F`, read delay 3) a read strobe lasts ~118 ns. The address is latched and
stable before /RD falls.

The core problem is that a GPIO's output value and its output enable come from the same peripheral (FUNCSEL). So
"CPU computes the byte, hardware gates the drive" cannot be split between SIO and PIO directly. Three ways to build it:

| | Data values from | Output enable from | Data latency | Turn-off after /RD↑ |
|---|---|---|---|---|
| **A. Core-only loop** | core 1 via SIO | core 1 via SIO | ~8 cyc | one loop pass (~8–10 cyc), jittery |
| **B. PIO + DMA chain** | DMA table lookup → PIO | PIO | ~15–20 cyc | 2–3 cyc |
| **C. Core + PIO mailbox** *(plan)* | core 1 → PIO RX-FIFO register → PIO | PIO | ~10 cyc | 2–3 cyc |

**Plan: C.** RP2350's PIO can join its RX FIFO as random-access registers that the system writes and the state
machine reads (`FJOIN_RX_GET`, `RXF0_PUTGET0`, `mov osr, rxfifo[0]`). *(Confirm the exact semantics in the RP2350
datasheet, §PIO, before committing; fallback is A.)*

- **Core 1** (nothing else runs on it; code and table in the core's local SRAM where possible):
  ```
  loop: in  = sio->gpio_in
        idx = (in >> 4) & 0x1FFF           ; ubfx
        w   = table[idx]                   ; pre-shifted GPIO word for the data pins
        pio->rxf0_putget0 = w
        b   loop
  ```
- **PIO SM "data"**: `mov osr, rxfifo[0]` / `out pins, 29`, forever. It owns the 8 data pins' *values*.
- **PIO SM "oe"**: wait /CS0 low and /RD low → `mov pindirs, x` (x = data mask) → wait /RD high →
  `mov pindirs, null`. It owns the data pins' *directions*. Drive stops 2–3 cycles after /RD rises, and a crashed
  core 1 cannot leave the shared bus driven.
- **Clock**: run `clk_sys` at 250–300 MHz (a common RP2350 overclock). At 300 MHz the data path is ~35 ns and
  turn-off ~10 ns, against a 118 ns window.
- **Bring-up order**: implement A first (one page of C, proves the pin map and table), measure with the built-in
  logic analyzer (1.4), then move to C.

### 1.2 Write path

PIO SM "wr" (all bus signals are in bank 0, so one `in pins, 32` captures address + data + strobes):
```
wait 0 gpio WR0          ; strobe starts
jmp pin skip             ; jmp-pin = /CS0: high means another device's write (SPU, CD...), ignore
nop [N]                  ; sample mid-strobe (N set from the write delay the monitor programs)
in pins, 32 / push       ; -> DMA ring buffer in RAM
skip: wait 1 gpio WR0
```
Exactly one capture per write, independent of core 1. Core 0 drains the ring.

### 1.3 Window contents and paging

The window is 8 KB of PSX-visible memory, backed by `table[8192]` (32-bit pre-shifted words = 32 KB). Core 0
rewrites it at will. The PSX never sees a torn byte, because each entry is one aligned word store.

### 1.4 Built-in logic analyzer

A spare PIO SM samples bank 0 at `clk_sys` (or every N cycles) into a RAM buffer on a trigger (/CS0 fall, /RESET
rise, a given address), then streams it to the host as a VCD. It is the scope for first boot: it measures the real
EXP1 timing at the BIOS hook and validates the read path.

### 1.5 Reset and boot control

- On power-up the board **holds /RESET low until the window holds the boot image**, then releases it. That way the
  hook can never be missed, whichever powers up first.
- `reset` from the host pulses /RESET. The console reboots, and the hook re-installs the monitor.
- /RESET held low with no host request means console off or in reset. That is reported to the host.

### 1.6 USB

TinyUSB (pico-sdk), **two CDC-ACM interfaces**: `cmd` (framed binary protocol) and `tty` (raw PSX printf stream).
macOS needs no driver (`/dev/cu.usbmodem*`). Framing: COBS + CRC-16, `{seq, op, len, payload}`. Full-speed bulk
≈ 1 MB/s. VRAM snapshots are RLE/LZ4-compressed on core 0 before sending.

---

## 2. Window protocol (PSX ↔ board)

Rule from `design.md`: **the PSX only writes to the board, and only reads from memory.** Reads have no side effects,
so core 1 never decodes them.

### 2.1 Layout (offsets within the 8 KB window; mirrored every 8 KB from `0x1F000000`)

**Boot layout** (what the BIOS sees at reset):

| Offset | Contents |
|---|---|
| `0x0000–0x007F` | zero (no "PIO SHELL" ID: the post-boot hook stays off) |
| `0x0080` | pre-boot entry → `0x1F000100` |
| `0x0084` | `"Licensed by Sony Computer Entertainment Inc."` |
| `0x0100–0x1FFF` | stage 0 (runs from EXP1) + monitor image |

**Run layout** (after the monitor signals "copied"):

| Offset | Dir | Contents |
|---|---|---|
| `0x0000–0x0FFF` | board→PSX | **page**: 4 KB slice of the board's staging buffer, selected by `PAGE` |
| `0x1000–0x10FF` | board→PSX | **command ring**: host requests (`head` written by board, `tail` acked by PSX write) |
| `0x1100–0x11FF` | board→PSX | status: magic, protocol version, board time, last-seq |
| `0x1F00` | PSX→board | `TTY` (byte writes) |
| `0x1F04` | PSX→board | `PAGE` (word: page number) |
| `0x1F08` | PSX→board | `ACK` (command ring tail) |
| `0x1F0C` | PSX→board | `EVENT` (crash / breakpoint / exit notifications; payload follows on `STREAM`) |
| `0x1800–0x1EFF` | PSX→board | **STREAM**: bulk upload. `sw` to any 4-aligned address = 4 byte writes, ordered by A0/A1 |

Bulk **down** (EXE, memory writes): the board fills its staging buffer, and the PSX copies page after page with
`lw` loops. Bulk **up** (VRAM, memory dumps, crash frames): the PSX does `sw` loops into STREAM.

### 2.2 Getting the PSX's attention

- **IRQ10** (the PIO interrupt, on the port): the board asserts it when the command ring is non-empty. The
  monitor's handler services commands *while the user program runs* (memory read/write, snapshot, halt).
- If the program masks interrupts or wedges the bus: **reset**. The host sees "no ACK within N ms" and escalates to
  /RESET. A warm-restart path can come later (a COP0 breakpoint set from the last good IRQ).

---

## 3. Monitor (PSX)

### 3.1 Boot sequence (verified against the decompile)

1. **Pre-boot hook** (`main.c:439`, `boot_main` → `exp_preboot`): runs right after reset, before `kernel_setup`
   and before the A0/B0/C0 tables exist. No BIOS calls. **Stage 0** (tiny, runs from EXP1 at 8-bit speed):
   - copy the monitor image from the window to its RAM home (3.3)
   - write a jump at `0x80000040` (debug exception vector) to the monitor's break handler
   - set COP0 `BPC = 0x80030000`, `BPCM = 0xFFFFFFFF`, `DCIC` = exec breakpoint enabled
   - write `ACK` "stage0 done" (the board then switches to the run layout) and return via `ra`
2. The BIOS initializes the kernel, copies the shell to `0x80030000` (`run_shell`, `main.c:553`) and jumps to it.
3. **Breakpoint fires** with the kernel up and the shell not yet run. The monitor clears `DCIC` and never returns into
   the shell. Because we never take the disc path, `clear_user_ram` (`main.c:325`, which wipes
   `0xA0010000..sp`) never runs, so the monitor survives.
4. **Monitor init**: hook TTY (`A(3Ch)`/`B(3Dh)` putchar → `TTY`), install an IRQ10 handler, hook the exception
   vector for crash capture, write "ready" to `EVENT`, then idle in the service loop.

### 3.2 Services

| Command | What the monitor does |
|---|---|
| `load` | read PS-X EXE header + text through `PAGE`, copy to `t_addr`, zero bss, flush cache |
| `exec` | set sp/gp (or kernel `Exec`), jump. The monitor stays resident (IRQ10 + exception hooks) |
| `peek`/`poke` | memory read (→ STREAM) / write (← PAGE) |
| `snapshot` | GPU `StoreImage` (GP0 `0xC0`) → GPUREAD → STREAM: VRAM rect, 15-bit |
| `halt`/`regs`/`cont` | halt in IRQ10 context, dump/modify the saved frame, resume |
| `break`/`step` | COP0 `BPC`/`BDA` hardware break/watchpoints. Step = breakpoint on the next PC (branch decode) |
| `crash report` | exception hook → `EVENT` + frame (EPC, Cause, BadVaddr, all GPRs) on STREAM |

On the host, `halt`/`regs`/`break`/`step`/`peek`/`poke` map onto a **GDB remote stub**, so `gdb`/`lldb` work as
well as the MCP tools.

### 3.3 Where the monitor lives

**Resident core in the kernel gap `0x8000C160–0x8000DFFF` (~7.8 KB).** From the decompile: kernel text/data/bss end at
`0x8920` (`kernel_bss_end`), the ROM routines' bss runs `0x9000–0xC160` (`rom_bss_end`), and the kernel heap is
`0xE000–0xFFFF` (`C_SysInitMemory(0xA000E000, 0x2000)`). Nothing in the kernel or the ROM touches `0xC160–0xDFFF`.
The only reference is the shell's `*(int *)0xA000DFFC` (`src/shell/cdctrl.c`), and the shell never runs under the
monitor.

Why below `0x80010000`: everything from `0x80010000` up belongs to the program by convention. Its load address is
there, its default stack is at `0x801FFF00`, and its heap often fills the space between. A resident in kernel space
costs the program no RAM, needs no linker or stack changes, and survives programs that use every byte. A port never
needs to know the monitor exists. The cost is size (~7.8 KB, so the core stays lean; larger tools such as a GDB
stub's extras or a decompressor can be loaded into user RAM on demand while a program is halted) and the usual caveat
that software which scribbles over kernel space will kill it. An OS port reclaims the area anyway, by design.

### 3.4 Build

Monitor = stage 0 (asm, ~256 B) + monitor (C + asm), built with **newscc**. Output: a flat image the host uploads
to the board, which serves it at boot.

---

## 4. Host daemon (Mac)

- Talks the `cmd` CDC protocol, tails `tty`, and keeps a session log.
- **MCP tools**: `build` (invokes the toolchain), `deploy`, `run`, `reset`, `tty_read`, `screenshot` (→ PNG),
  `peek`/`poke`, `regs`, `break`/`step`/`cont`, `capture_bus` (→ VCD).
- **GDB remote** on a local TCP port, backed by the same session.

---

## 5. Testing without (and with) hardware

| Layer | Before hardware | On hardware |
|---|---|---|
| Window protocol, monitor, daemon | **Emulator shim** (open question 3): an EXP1 device in PCSX-Redux that speaks the board's USB protocol over a socket. The daemon can't tell it from the board | — |
| Bus firmware logic | Unit tests on the Mac (table building, `ADDR_BITS` permutation, framing) | Built-in logic analyzer |
| Bus timing | — | Logic analyzer at the BIOS hook, then speed sweeps of `0x1F801008` |

---

## 6. Milestones

1. **Protocol spec frozen**: this doc's section 2, plus the USB frame format.
2. **Board alive**: firmware path A serves a static window. The PSX boots with a "hello" stage 0 that writes `TTY`.
   *First light: text from real hardware on the Mac.*
3. **Takeover**: breakpoint handoff, resident monitor, `load`/`exec`, TTY hook. *An agent compiles, deploys and reads
   printf output.*
4. **Eyes**: `snapshot` → PNG.
5. **Debugger**: crash reports, halt/regs/break/step, GDB stub.
6. **Hardening**: firmware path C, overclock, faster EXP1 timing, IRQ10 servicing while programs run.

## Status

- **Stage 0: working in the emulator** (`psx/stage0`, built with newscc by `psx/build.sh`). 1200 bytes, no data/bss.
  Checks for the board, pages the payload in from `0xB0070000…`, writes `j entry` at `0x80000040`, arms the COP0
  execution breakpoint at `0x80030000` (DCIC `0xE1800000`), returns to the BIOS. Falls back to a plain boot when no
  board answers or a payload page is missing (EVENT `0x535400F0`/`F1`/`F2`).
- **mon0: test payload** (`psx/mon0`), 432 bytes at `0x8000C160`. Breakpoint handler disarms DCIC and leaves the
  exception with `rfe` into `mon_main`, which echoes the RX ring to TTY.
- `tools/pipehost.py boot` against `pcsx-redux -pipe`: the takeover fires after KERNEL SETUP (~1.75 s emulated) and RX
  echo round-trips. Fallback verified with no payload staged.
- **Monitor v1: working in the emulator** (`psx/mon`, `docs/monitor.md`): putchar hook, exception hook (interrupt
  servicing, crash/break stops), EXE load/exec, peek/poke, halt/regs/continue, hardware breakpoints, VRAM snapshots.
  4.7 KB + 1.2 KB bss in the kernel gap.
- **Host + MCP: working** (`tools/psxpipe`, `.mcp.json`): 17 tools; `tools/test_monitor.py` passes 13/13 on the shim.
- **RP2350 firmware: builds** (`fw/`, pico-sdk 2.3.1, ARM GCC 15.2 in `fw/.toolchain/`; `fw/build.sh` ->
  `build/fw/psx_pio.uf2`, 53 KB, runs from SRAM). Path A read loop on core 1 (8 instructions, ~40 ns/pass at
  250 MHz), PIO write capture + DMA ring, L1 window and L2 link ported from the shim, logic analyzer, BOOTSEL-over-
  USB for reflashing. Pin map generated from `GPIO_MAP` (`fw/src/pins_gen.h`). Untested on hardware.
- **Dual target: RP2350 and RP2040** (`fw/build.sh [rp2350|rp2040|all]`, CMake `-DPSX_CHIP=`). Both use the Pico
  pinout and the board's GPIO map (GP0-22, 26-28: nothing on GP23-25/29, so Pico W / 2 W modules are safe too).
  The RP2040 build differs in: 264 KB SRAM, so the page store drops to 16 pages (64 KB; HELLO reports it, the
  host adapts), the write ring to 16 KB, the capture buffer to 4096 samples and the host-bound buffer to 16 KB;
  no endless DMA, so a second chained channel reloads the write-capture count; HELLO flags bit 1 = RP2040.
  The read loop compiles to 11 cycles idle / 13 driving on the M0+ (44-52 ns at 250 MHz, vs ~40 ns on the
  M33), so worst-case data is driven ~60 ns into the 118 ns strobe: thinner margin, measure at bring-up step 5.
  250 MHz is ~1.9x the RP2040's rating (common at 1.20 V, not guaranteed). Verified off-console on a Pico.
- **The shim runs the firmware's protocol code.** `fw/src/window.c` and `link.c` compile into PCSX-Redux unmodified
  (`emu/pipe-cart.patch`: a symlink, pico-sdk/TinyUSB stand-in headers, and glue standing in for `bus.c`). The
  monitor suite (13/13) and the stage 0 fallback pass against it, so only `bus.c`, `capture.c`, USB and timing
  are new on bring-up day.
- newscc notes: link addresses are bare hex (`ld2.11 -T bf000000`); the assembler wants `j reg`, not `jr reg`.

## Decisions

- **The board is a dumb pipe.** The RP2350 serves the window, captures writes, moves pages and drives /RESET and
  /IRQ10. Intelligence lives in the monitor and the host. The **monitor image is uploaded by the Mac** (the firmware
  holds no PSX code). Updating the monitor = upload + /RESET.
- **Monitor compiler: newscc** (MIPS compilers 2.11, the BIOS's own compiler, recompiled to native). It is
  hardware-authentic and fast.
- **Firmware: C + pico-sdk** (TinyUSB, RP2350 PIO support).

## Bulk transfer (EXE deploy)

| Link | Rate (estimate) |
|---|---|
| Mac → RP2350, USB FS CDC | ~0.8–1.0 MB/s (**the bottleneck**) |
| RP2350 → PSX, EXP1 `lw` copy loop | ~3–5 MB/s (measure at first light) |

- **Streaming:** the RP2350 keeps a ring of 4 KB pages (~400 KB staging). The PSX requests page *n* via `PAGE` and
  waits for "page *n* mapped" in status. A full-RAM EXE (~1.8 MB) takes ~2 s; a typical 200–400 KB one, ~0.2–0.5 s.
- **Compression end to end:** the host LZ4-compresses, the monitor decompresses. The board stays a pipe, and both
  links carry fewer bytes.
- **Delta deploy:** on a warm redeploy, the monitor reports per-page checksums and the host sends only changed pages.
  After a reset the BIOS copies the shell over `0x80030000–0x80098000`, so the first deploy after a reset is full.
- **DMA5** (EXP1 → RAM without the CPU) is unexplored. DREQ5/DACK5 are not wired. Only relevant if the bus ever
  becomes the bottleneck.

## Cold boot: the board as the BIOS ROM (planned)

Purpose: the first program of a blank SST39VF040 on the BIOS carrier, and recovery from any bad flash, with no
external programmer. Not built yet; waiting on carrier details.

- **Problem:** an erased flash reads 0xFF. 0xFFFFFFFF is opcode 0x3F (reserved instruction), so the CPU spins on
  RI exceptions at the BEV vector 0xBFC00180. The flash also *drives* 0xFF on every ROM read, and D0-D7 is shared,
  so the board can't simply drive over it.
- **Carrier requirements:** a jumper that holds the flash's /OE high (the flash goes quiet on reads, but SST writes
  need /OE high anyway, so programming still works: blind, with max timings of 20 µs/byte, 25 ms/sector and
  100 ms/chip). /WE goes by flywire to the bus /WR (EXP1 pin 64). Fallback: power up with the chip out of a socketed
  carrier.
- **Board cold mode:** core 1's drive gate becomes /RD alone instead of /CS0 & /RD (the mask is loaded when core 1
  starts; relaunch to switch). The 8 KB window then also mirrors at 0xBFC00000; reset (0x000) and the exception
  vector (0x180) are both inside it. Write capture stays /CS0-gated. No extra memory, same loop speed.
- **Cold stage 0** (host SET_BOOT, then a /RESET pulse): trimmed `rom/reset.s` + `rom/boot.s` init (ROM timing
  0x13243F, RAM_SIZE 0xB88, EXP1 base/delay, COM_DELAY, SR/Cause, sp) → jump to the same bytes via 0xBF000xxx
  (now /CS0 fetches) → write EVENT "cold handover", board relaunches core 1 in /CS0 mode and acks in STATUS →
  normal stage 0 page loader → bare-metal EXE (no kernel, no BIOS calls).
  Safety rule: until handover, the only bus reads are our own fetches. No SPU/CD access.
- **Flasher EXE:** polls the RX ring; SST command sequence (0x5555←AA, 0x2AAA←55, 0x5555←A0, addr←data) into
  0x1FC00000; 4 KB sectors, so only changed sectors need erasing; then asks for the jumper to go back
  (safe while running from RAM) and reports a readback CRC.
- **ROM-region writes reach the bus:** settled by prior art. Existing flashers, loaded with UniROM from cheap
  Action Replay clones, program BIOS flash in-system. Optional sanity check: a logic-analyzer capture on /WR0 with
  /CS0 high while writing 0x1FC05555. In the shim: boot Redux with an all-0xFF BIOS image.

## Open questions

1. Emulator shim: **working** (`emu/`). PCSX-Redux + `pipe-cart.patch` (508 lines: an EXP1 device implementing L1, L2
   over TCP, IRQ10, reset). `emu/build-shim.sh` rebuilds it. Run `pcsx-redux -bios <bios> -pipe -interpreter -run`,
   then `tools/pipehost.py smoke`: the stock SCPH-5501 BIOS runs a hand-assembled stage 0 from the window and
   "HELLO FROM PSX" arrives at the host (pre-boot hook fires 11.7 ms after reset).

