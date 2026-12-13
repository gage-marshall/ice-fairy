# Monitor (v1)

The resident debug monitor: `psx/mon/` (newscc), loaded by stage 0, living in the kernel gap
`0x8000C160–0x8000DFFF`. Current size: 4.7 KB code+data, plus 1.2 KB bss (frame + 1 KB exception stack).

## What it hooks

| Hook | How | Effect |
|---|---|---|
| Takeover | stage 0 points the debug vector `0x80000040` at `mon_vector_debug` and arms a COP0 break at `0x80030000` | first debug exception: disarm, `rfe` into `mon_boot` (kernel up, shell never runs) |
| Console | `A(3Ch)` and `B(3Dh)` slots → `mon_putchar` | BIOS `printf` and `putchar` go to the pipe's TTY register (`\r` dropped) |
| Exceptions | `0x80000080` → `j mon_vector_general`; the kernel's original 4-word stub is copied and chained to | every interrupt services the pipe; crashes and `break` stop the program |
| IRQ10 | `I_MASK` bit 10 re-enabled at every interrupt; `IRQ_CTRL` enable | the host's doorbell makes the monitor answer within one interrupt |

Exception entry saves a 38-word frame (reason, r1–r31 by register number, hi, lo, epc, cause, sr, badvaddr) on the
monitor's own stack and calls `mon_exception`, which returns *chain* (to the kernel) or *resume* (rfe to EPC).

- interrupt: service the pipe; if the host asked to halt, stop here. Then chain.
- syscall: chain.
- `break`: stop (reason 2); continue resumes after the instruction. `crt0` ends programs with `break 0x3FF`.
- COP0 hardware breakpoint (via the debug vector): stop (reason 4), one-shot.
- anything else (address/bus error, reserved instruction, overflow...): stop (reason 3, "crash").

While stopped the monitor loops in exception context, servicing commands until `CONT`.

## Messages (L3 type range 0x04xx)

Requests go in the RX ring; replies come on the TX stream with the request's tag (`psx/mon/mon.h`).

| Type | Name | Payload | Reply |
|---|---|---|---|
| `0x0410` | PING | u32 cookie | ACK(cookie) |
| `0x0411` | PEEK | u32 addr, u32 len | DATA (len bytes) |
| `0x0412` | POKE | u32 addr, bytes (≤ 1000) | ACK |
| `0x0413` | POKE_PAGES | u32 addr, u32 first_page, u32 len | ACK |
| `0x0404` | EXEC | u32 first_page (a PS-X EXE in pages) | ACK(0) when accepted, then EXEC(pc, tag 0) as it starts, or ACK(error) |
| `0x0415` | HALT | — | STOP(1) |
| `0x0416` | CONT | — | ACK |
| `0x0417` | REGS | — | STOP(5) |
| `0x0418` | SETREG | u32 frame index, u32 value | ACK |
| `0x0419` | VRAM | u32 y<<16\|x, u32 h<<16\|w | DATA (15-bit pixels, rows) |
| `0x041A` | BREAK | u32 addr (0 clears) | ACK |
| `0x041B` | DISCBOOT | u32 first_page, u32 len (the loader, `discboot.bin`) | ACK(0) when accepted, then EXEC(pc, tag 0) as the disc's EXE starts, or ACK(error) |

Unsolicited: `HELLO` (u32 version, base, end) at boot; `STOP` (u32 reason + frame) when a program stops; `EXEC`
when a program starts. ACK status: 0 ok, 1 page missing, 2 bad EXE, 3 busy (a program owns the machine: reset first),
4 nothing stopped, 5 unknown command, 6 disc boot: no disc / never judged / read failed, 7 disc boot: no unlock
worked, 8 disc boot: boot file not in the root directory.

EXEC runs only from the idle monitor: the host resets first, so every run starts from a clean kernel. Large
streams (EXEs bigger than the board's page store) work: the monitor keeps re-requesting a page until it is
mapped, and the host stages pages ahead as it sees the requests (`EVENT` PAGE/PAGE MISS).

## Host side

- `tools/psxpipe/`: `link.py` (L2 frames), `host.py` (board + L3 + monitor operations, PNG screenshots),
  `emulator.py` (start/stop the shim), `mcp_server.py` (the MCP tools).
- `tools/psx-mcp` + `.mcp.json`: the MCP server for Claude Code. `PSX_LINK=tcp:localhost:6698` (shim) or
  `serial:/dev/cu.usbmodemXXXX` (the board, once its firmware exists).
- `tools/test_monitor.py`: end-to-end test against the shim (13 checks).

MCP tools: `psx_emulator`, `psx_status`, `psx_build`, `psx_boot_monitor`, `psx_reset`, `psx_run`, `psx_tty`,
`psx_wait_stop`, `psx_halt`, `psx_continue`, `psx_regs`, `psx_set_register`, `psx_peek`, `psx_poke`,
`psx_breakpoint`, `psx_screenshot`, `psx_board_events`.

## Known limits (v1)

- A program that rewrites `0x80000080` (calls `InstallExceptionHandlers` again) or keeps interrupts masked loses
  the monitor until reset. Reset always recovers.
- Hardware breakpoints are one-shot. No single-step yet.
- VRAM reads use GPU port I/O: take screenshots while stopped, or accept tearing.
- No GDB stub yet; no decompressor (EXEs travel uncompressed).

## Disc boot

DISCBOOT boots the disc in the drive the way the BIOS would after the shell, minus the shell's decision. The
shell refuses a disc whose GetID says it failed the region (SCEx) check, and GetID always will for a burned
disc. The CD controller itself will still read it after the unlock commands `$50`–`$56`: they set
`unlock_flags` bit 7, which makes ReadN and ReadS skip the check (`psx-cd-decomp`, `docs/region.md`).

The loader (`psx/mon/discboot.c`, about 4 KB) does not fit in the kernel gap, so it is a separate blob: the
host streams `build/psx/discboot.bin` with the request, and the monitor copies it to `0x801F8000` and calls it
with interrupts still off. It:

1. sends Init, Setmode `$80`, then polls GetID until the drive has judged the disc. GetID is refused until
   then, and so is ReadN.
2. if the disc failed, walks `$50`–`$56` with `"of America"`, then `"(Europe)"`, then `"Inc."` as the fifth
   fragment, until a ReadN of sector 16 works. Every unlock step replies INT5 whether it worked or not, so the
   read is the only test. A licensed disc skips this.
3. reads SYSTEM.CNF from the root (defaults `PSX.EXE;1`, TCB 4, EVENT 16, STACK `801FFF00` without one), and
   calls `SetConf` (A(9Ch)) as `boot_system` does.
4. loads the BOOT EXE: header check, text by DMA in whole sectors, bss zeroed. It then starts with sp = STACK,
   as the BIOS does (it ignores the header's stack fields).

Limits: root directory only; the EXE, text and bss, must end below `0x801F8000` (the loader, then its sector buffer at
`0x801FD000`). The unlock lasts until Reset `$1C`, a decoder reset or power-off; Init does not clear it. It is
traced in the SCPH-5501's CD firmware (`sc430930`); SCPH-7500 and later reworked the check and are unverified.

Host: `PSX.disc_boot()` in `tools/psxpipe/host.py`; MCP tool `psx_disc_boot`. To try it without hardware, start the shim with a disc in the drive:
`psx_emulator('start', disc='build/disc/perfect.cue')`. Redux's GetID calls every disc licensed, so this only
exercises the licensed path.
