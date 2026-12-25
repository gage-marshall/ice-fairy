"""MCP server for the PSX-PIO pipe: lets an agent build, deploy, run and debug code on a PlayStation.

Talks to the real board (PSX_LINK=serial:/dev/cu.usbmodemXXXX) or the emulator shim
(PSX_LINK=tcp:localhost:6698, the default; psx_emulator can start it).
"""
import functools
import os
import subprocess
import time

import anyio
from mcp.server.mcpserver import Image, MCPServer

from . import emulator
from .host import BUILD, ROOT, Psx, PsxError, REG_NAMES, STOP_REASONS
from .link import LinkError

LINK = os.environ.get("PSX_LINK", "tcp:localhost:6698")   # serial:auto finds the board by its USB name
SHOTS = os.path.join(ROOT, "build", "screenshots")

server = MCPServer(
    "psx",
    instructions=(
        "Drive a real PlayStation (or the PCSX-Redux shim) through the PSX-PIO parallel-port board.\n"
        "Typical loop: psx_build -> psx_run(exe) -> read the returned console output and any stop report -> "
        "psx_screenshot / psx_regs / psx_peek to investigate -> psx_continue or fix and run again.\n"
        "psx_run resets into a fresh monitor first, so each run starts from a clean console. "
        "Programs stop (and report registers) on crashes and on `break` instructions. "
        "Without hardware, call psx_emulator('start') first. Addresses accept hex strings like '0x80010000'."),
)

_psx = None


def psx():
    global _psx
    if _psx is None or _psx.link is None or not _psx.link.alive:
        _psx = Psx(LINK)
        _psx.connect()
    return _psx


def num(v):
    return int(v, 0) if isinstance(v, str) else int(v)


def tool(fn):
    """Run the blocking body in a worker thread; turn pipe errors into readable tool errors."""
    @functools.wraps(fn)
    async def wrapper(*args, **kwargs):
        try:
            return await anyio.to_thread.run_sync(functools.partial(fn, *args, **kwargs))
        except (PsxError, LinkError, OSError, ValueError) as e:
            global _psx
            if isinstance(e, (LinkError, OSError)) and _psx:
                _psx.close()
                _psx = None
            raise RuntimeError(f"{type(e).__name__}: {e}") from None
    return server.tool()(wrapper)


def hexdump(addr, data):
    lines = []
    for off in range(0, len(data), 16):
        row = data[off:off + 16]
        text = "".join(chr(b) if 32 <= b < 127 else "." for b in row)
        lines.append(f"{addr + off:08x}  {row.hex(' '):<47}  {text}")
    return "\n".join(lines)


def stop_text(stop):
    return stop.describe() if stop else "no stop"


@tool
def psx_emulator(action: str = "status", visible: bool = False, disc: str = "") -> str:
    """Start, stop or check the PCSX-Redux emulator shim (stands in for the hardware). action: start | stop | status.
    visible=True opens the Redux window so a person can watch. disc: an image to put in the drive on start
    (e.g. 'build/disc/perfect.cue'), for psx_disc_boot; empty leaves the drive empty."""
    global _psx
    if action == "start":
        msg = emulator.start(visible=visible, disc=disc or None)
        _psx = None
        return msg + "\nlog: build/emulator.log"
    if action == "stop":
        if _psx:
            _psx.close()
            _psx = None
        return emulator.stop()
    return "running" if emulator.running() else "not running (started by this server)"


@tool
def psx_status() -> str:
    """Link, board, console and monitor state, and the last stop."""
    p = psx()
    lines = [f"link: {p.url} ({'emulator shim' if p.board.get('emulator') else p.board.get('chip', 'RP2350') + ' board'}), "
             f"firmware {p.board['firmware']}, protocol {p.board['protocol']}, {p.board['pages']} pages",
             f"console: {'running' if p.console_running else 'off / in reset' if p.console_running is False else 'unknown'}",
             f"monitor: {'up ' + str({k: hex(v) for k, v in p.monitor.items()}) if p.monitor else 'not up'}",
             f"program started since reset: {p.started}"]
    if p.last_stop:
        lines.append("last stop: " + p.last_stop.describe().splitlines()[0])
    return "\n".join(lines)


@tool
def psx_build(target: str = "psx") -> str:
    """Build code. target 'psx': stage 0, the monitor and test programs with newscc (psx/build.sh).
    target 'firmware': the board firmware for both chips (fw/build.sh -> build/fw/psx_pio.uf2 for the RP2350,
    build/fw/psx_pio_rp2040.uf2 for the RP2040)."""
    script = {"psx": "psx/build.sh", "firmware": "fw/build.sh"}[target]
    r = subprocess.run([os.path.join(ROOT, script)], cwd=ROOT, capture_output=True, text=True)
    out = (r.stdout + r.stderr).strip()
    if r.returncode:
        raise RuntimeError(f"build failed (exit {r.returncode}):\n{out}")
    return out


@tool
def psx_boot_monitor() -> str:
    """Upload stage 0 + the monitor to the board and reset the console into the monitor. Needed once per board power-up (psx_run does it if necessary)."""
    p = psx()
    mon = p.load_monitor()
    return f"monitor up at {mon['base']:#x}..{mon['end']:#x} (v{mon['version']})\n{p.read_tty()}"


@tool
def psx_reset() -> str:
    """Reset the console. The monitor comes back up; any running program is gone."""
    p = psx()
    p.ensure_monitor()
    mon = p.reset()
    return f"reset; monitor up (v{mon['version']})\n{p.read_tty()}"


@tool
def psx_run(exe: str, settle_seconds: float = 2.0, files: str = "") -> str:
    """Reset into a fresh monitor, load a PS-X EXE and start it. Returns the console output after settle_seconds, and the stop report if it crashed or hit a break. While this server stays connected it serves the program's host-file calls (psx/sdk/host.h).

    exe: path to a PS-X EXE (relative to the repo, e.g. build/psx/hello.exe).
    files: the directory those calls see (default build/hostfs/NAME, NAME being the EXE's name)."""
    p = psx()
    path = exe if os.path.isabs(exe) else os.path.join(ROOT, exe)
    name = os.path.splitext(os.path.basename(path))[0]
    root = files or os.path.join(ROOT, "build", "hostfs", name)
    p.serve_files(root if os.path.isabs(root) else os.path.join(ROOT, root))
    p.stops.clear()
    pc = p.run_exe(path, settle=0)
    stop = p.wait_stop(settle_seconds)
    out = [f"started at pc={pc:#010x}", "--- console ---", p.read_tty().rstrip()]
    if stop:
        out += ["--- stopped ---", stop.describe()]
    else:
        out.append("--- still running ---")
    return "\n".join(out)


@tool
def psx_disc_boot(settle_seconds: float = 2.0, log: bool = False) -> str:
    """Boot the disc in the console's drive without the shell's licence check (no modchip): reset into a fresh monitor, unlock the CD controller ($50-$56), read SYSTEM.CNF and start its EXE. Needs build/psx/discboot.bin (psx_build). log=True uses discboot_log.bin and also returns every CD command and reply, GetID's verdict, the unlock attempts and each sector read, also when the boot fails. Returns the console output after settle_seconds, and the stop report if it crashed."""
    p = psx()
    p.stops.clear()
    try:
        pc = p.disc_boot(settle=0, log=log)
    except PsxError as e:
        if not log:
            raise
        time.sleep(0.5)
        return "\n".join([f"disc boot failed: {e}", "--- CD log ---", *p.discboot_log(),
                          "--- console ---", p.read_tty().rstrip()])
    stop = p.wait_stop(settle_seconds)
    out = [f"disc EXE started at pc={pc:#010x}"] + (["--- CD log ---", *p.discboot_log()] if log else []) + [
        "--- console ---", p.read_tty().rstrip()]
    if stop:
        out += ["--- stopped ---", stop.describe()]
    else:
        out.append("--- still running ---")
    return "\n".join(out)


@tool
def psx_tty(clear: bool = True) -> str:
    """Console output (printf etc.) received since the last read."""
    return psx().read_tty(clear) or "(no new output)"


@tool
def psx_wait_stop(timeout_seconds: float = 5.0) -> str:
    """Wait for the running program to stop (crash, break, breakpoint). Returns the stop report and new console output."""
    p = psx()
    stop = p.wait_stop(timeout_seconds)
    return f"{stop_text(stop) if stop else 'still running after %.1fs' % timeout_seconds}\n--- console ---\n{p.read_tty()}"


@tool
def psx_halt() -> str:
    """Stop the running program (serviced at its next interrupt) and report its registers."""
    return stop_text(psx().halt())


@tool
def psx_continue(wait_seconds: float = 1.0) -> str:
    """Resume a stopped program. Waits up to wait_seconds for the next stop and returns new console output."""
    p = psx()
    p.cont()
    stop = p.wait_stop(wait_seconds)
    return f"{stop_text(stop) if stop else 'running'}\n--- console ---\n{p.read_tty()}"


@tool
def psx_regs() -> str:
    """Registers of the stopped program (pc, cause, all GPRs)."""
    return stop_text(psx().regs())


@tool
def psx_set_register(name: str, value: str) -> str:
    """Change a register of the stopped program before continuing. name: one of at v0 v1 a0-a3 t0-t9 s0-s7 k0 k1 gp sp fp ra hi lo epc."""
    if name not in REG_NAMES[1:35]:
        raise ValueError(f"unknown register {name!r}")
    psx().set_reg(name, num(value))
    return f"{name} = {num(value):#010x}"


@tool
def psx_peek(address: str, length: int = 64) -> str:
    """Read memory (RAM, scratchpad, I/O) as a hex dump. Works while a program runs (serviced at interrupts) or is stopped."""
    a = num(address)
    return hexdump(a, psx().peek(a, length))


@tool
def psx_poke(address: str, hex_bytes: str) -> str:
    """Write bytes to memory. hex_bytes like '00 11 22 33' or '00112233'."""
    data = bytes.fromhex(hex_bytes.replace(" ", ""))
    psx().poke(num(address), data)
    return f"wrote {len(data)} bytes at {num(address):#010x}"


@tool
def psx_breakpoint(address: str) -> str:
    """Set a one-shot hardware execute breakpoint (COP0) at an address; '0' clears it. The program stops when it gets there."""
    psx().break_at(num(address))
    return f"breakpoint {'cleared' if num(address) == 0 else 'set at %#010x' % num(address)}"


@tool
def psx_screenshot(x: int = 0, y: int = 0, width: int = 320, height: int = 240):
    """Read a rectangle of VRAM (15-bit) and return it as an image, also saved under build/screenshots/. Best taken while stopped."""
    png = psx().screenshot_png(x, y, width, height)
    os.makedirs(SHOTS, exist_ok=True)
    path = os.path.join(SHOTS, time.strftime("%Y%m%d-%H%M%S") + f"-{x}-{y}-{width}x{height}.png")
    open(path, "wb").write(png)
    return Image(data=png, format="png")


BOOT_VOLUMES = ("/Volumes/RP2350*", "/Volumes/RPI-RP2*")
UF2_FOR = {"RP2350": "build/fw/psx_pio.uf2", "RP2040": "build/fw/psx_pio_rp2040.uf2"}


def _boot_volumes():
    import glob
    return [v for g in BOOT_VOLUMES for v in glob.glob(g)]


def _volume_chip(vol):
    """The chip behind a bootloader drive, from its INFO_UF2.TXT ("Model: Raspberry Pi RP2" is the RP2040)."""
    try:
        info = open(os.path.join(vol, "INFO_UF2.TXT")).read()
    except OSError:
        info = ""
    return "RP2350" if "RP2350" in info or os.path.basename(vol).startswith("RP2350") else "RP2040"


@tool
def psx_flash_firmware(uf2: str = "") -> str:
    """Flash the board firmware. A running board is rebooted into its USB bootloader over the link; a blank
    board must be plugged in with BOOTSEL held. The UF2 matching the chip's bootloader (RP2350 or RP2040) is
    copied to its drive, unless `uf2` names one."""
    import shutil
    global _psx
    if not _boot_volumes():
        try:
            p = psx()
            if p.board.get("emulator"):
                raise RuntimeError("PSX_LINK points at the emulator, not a board")
            try:
                p.link.request(0x0F, timeout=2)
            except LinkError:
                pass                    # it rebooted before the reply got out
            p.close()
            _psx = None
        except (LinkError, OSError) as e:
            raise RuntimeError(f"no board answering ({e}). Hold BOOTSEL while plugging it in, then retry.")
        end = time.time() + 15
        while not _boot_volumes() and time.time() < end:
            time.sleep(0.25)
    vols = _boot_volumes()
    if not vols:
        raise RuntimeError("the board's USB bootloader drive did not appear")
    chip = _volume_chip(vols[0])
    uf2 = uf2 or UF2_FOR[chip]
    path = uf2 if os.path.isabs(uf2) else os.path.join(ROOT, uf2)
    if not os.path.exists(path):
        raise RuntimeError(f"{uf2} not built: run psx_build('firmware')")
    shutil.copy(path, vols[0])
    end = time.time() + 15
    while _boot_volumes() and time.time() < end:
        time.sleep(0.25)
    time.sleep(2)
    return f"flashed {os.path.basename(path)} to the {chip} via {vols[0]}; the board rebooted into it"


@tool
def psx_capture(trigger: str = "cs0", samples: int = 8192, divider: int = 4, reset: bool = True,
                check_boot: str = "build/psx/stage0.bin") -> str:
    """Board logic analyzer: sample all bus lines and summarize window bus cycles (strobe widths, addresses, data).
    trigger: 'now' | 'cs0' (first window access: the BIOS's license check) | 'reset' (/RESET rising).
    reset: pulse /RESET after arming, so the capture catches the boot. divider: sample period in 4 ns steps
    (4 = 16 ns; 8192 samples = 131 us). check_boot: boot image the reads are checked against ('' = no check;
    use '' too if no boot image has been uploaded). Saves build/captures/*.vcd. Board only."""
    from .host import capture, summarize, write_vcd
    p = psx()
    samples_ = capture(p, trigger, samples, divider, reset=reset)
    boot = open(os.path.join(ROOT, check_boot), "rb").read() if check_boot else None
    os.makedirs(os.path.join(ROOT, "build", "captures"), exist_ok=True)
    path = os.path.join(ROOT, "build", "captures", time.strftime("%Y%m%d-%H%M%S") + f"-{trigger}.vcd")
    write_vcd(samples_, divider, path)
    return summarize(samples_, divider, boot) + f"\nVCD: {os.path.relpath(path, ROOT)}"


@tool
def psx_board_events(count: int = 20) -> str:
    """The last raw board events (page requests, ring acks, EVENT codes such as stage 0 progress): low-level link debugging."""
    from .host import EV_STAGE0
    names = {0x0F00: "PAGE", 0x80000F00: "PAGE MISS", 0x0F04: "RX_TAIL", 0x0F08: "IRQ_CTRL", 0x0F10: "EVENT"}
    lines = []
    for reg, val, t in psx().events[-count:]:
        note = EV_STAGE0.get(val, "") if reg == 0x0F10 else ""
        lines.append(f"{t / 1e6:10.6f}s  {names.get(reg, hex(reg)):9s} {val:#010x}  {note}")
    return "\n".join(lines) or "(none)"


def main():
    server.run("stdio")


if __name__ == "__main__":
    main()
