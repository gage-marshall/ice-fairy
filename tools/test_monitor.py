#!/usr/bin/env python3
"""End-to-end monitor test: boot, run hello.exe, break/regs/continue, crash, screenshot, halt/continue.
Against the emulator shim by default; PSX_LINK=serial:auto runs it on the real board."""
import os, sys, struct, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from psxpipe import emulator
from psxpipe.host import Psx, BUILD

ok = True
def check(name, cond, detail=""):
    global ok
    ok &= bool(cond)
    print(f"{'PASS' if cond else 'FAIL'}  {name}{('  ' + detail) if detail else ''}")

LINK = os.environ.get("PSX_LINK")                # set (e.g. serial:auto) to test the real board
if not LINK:
    print(emulator.start())
try:
    psx = Psx(LINK or "tcp:localhost:6698")
    mon = psx.load_monitor()
    check("monitor up", mon and mon["base"] == 0x8000C160, f"{mon}")
    check("monitor tty", "monitor: up" in psx.read_tty())

    pc = psx.run_exe(os.path.join(BUILD, "hello.exe"), settle=0)
    check("exec", pc == 0x80010000, f"pc={pc:#x}")
    stop = psx.wait_stop(10)
    out = psx.read_tty()
    print(out, end="")
    check("printf through the putchar hook", "hello from newscc" in out and "line 3 of 3" in out)
    check("stopped at break", stop and stop.reason == 2, stop.describe().splitlines()[0] if stop else "no stop")

    regs = psx.regs()
    check("regs while stopped", regs.regs["epc"] == stop.regs["epc"])
    counter = psx.peek(0x80010000, 16)
    check("peek", len(counter) == 16, counter.hex())

    png = psx.screenshot_png(0, 0, 192, 64)
    open("build/test-screenshot.png", "wb").write(png)
    pix = psx.vram(0, 0, 192, 1)
    px = [struct.unpack_from("<H", pix, 2 * x)[0] for x in (10, 74, 138)]
    check("vram: red, green, blue squares", px == [0x001F, 0x03E0, 0x7C00], " ".join(f"{p:04x}" for p in px))

    psx.cont()
    stop = psx.wait_stop(10)
    out = psx.read_tty()
    print(out, end="")
    check("continued past the break", "continued after the break; counter = 1234" in out)
    check("crash reported", stop and stop.reason == 3 and stop.regs["badvaddr"] == 1,
          stop.describe().splitlines()[0] if stop else "no stop")
    if stop:
        print(stop.describe())

    pc = psx.run_exe(os.path.join(BUILD, "demo.exe"), settle=1.5)
    out = psx.read_tty()
    check("demo runs", "frame 60" in out or "frame 0" in out, out.strip().splitlines()[-1] if out.strip() else "")
    stop = psx.halt()
    check("halt a running program (serviced at an interrupt)", stop and stop.reason == 1,
          stop.describe().splitlines()[0] if stop else "no stop")
    psx.read_tty()
    psx.cont()
    check("continue after halt", psx.wait(lambda: b"frame" in psx.tty, 8))

    psx.poke(0x80100000, b"PIPE-POKE-TEST")
    check("poke/peek round trip", psx.peek(0x80100000, 14) == b"PIPE-POKE-TEST")

    mon = psx.reset()
    check("reset back to the monitor", mon is not None)
finally:
    if not LINK:
        print(emulator.stop())
print("ALL PASSED" if ok else "SOME FAILED")
sys.exit(0 if ok else 1)
