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

Unsolicited: `HELLO` (u32 version, base, end) at boot; `STOP` (u32 reason + frame) when a program stops; `EXEC`
when a program starts. ACK status: 0 ok, 1 page missing, 2 bad EXE, 3 busy (a program owns the machine: reset first),
4 nothing stopped, 5 unknown command.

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
