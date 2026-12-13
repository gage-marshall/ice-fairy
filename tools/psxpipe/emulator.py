"""Start/stop the emulator shim (PCSX-Redux + pipe-cart.patch) so tools can run without hardware."""
import os
import subprocess
import time

from .host import ROOT

REDUX = os.path.join(ROOT, "emu", "pcsx-redux", "pcsx-redux")
DEFAULT_BIOS = os.path.expanduser("~/scph5501/build/scph5501.bin")
LOG = os.path.join(ROOT, "build", "emulator.log")

_proc = None


def start(bios=DEFAULT_BIOS, port=6698, timeout=20, visible=False, disc=None):
    """visible=True opens the normal Redux window (screen, debugger, VRAM viewer) instead of running headless.
    disc: a .cue/.bin/.iso to put in the drive (relative paths are from the repo root); none leaves it empty."""
    global _proc
    if _proc and _proc.poll() is None:
        return f"already running (pid {_proc.pid})"
    if not os.path.exists(REDUX):
        raise RuntimeError(f"{REDUX} not built: run emu/build-shim.sh")
    iso = []
    if disc:
        disc = os.path.abspath(os.path.join(ROOT, disc))   # Redux runs from its own directory
        if not os.path.exists(disc):
            raise RuntimeError(f"no disc image at {disc}")
        iso = ["-iso", disc]
    os.makedirs(os.path.dirname(LOG), exist_ok=True)
    log = open(LOG, "w")
    ui = ["-stdout"] if visible else ["-cli", "-stdout"]
    _proc = subprocess.Popen([REDUX] + ui + ["-bios", bios] + iso + ["-pipe", "-pipe-port", str(port),
                              "-interpreter", "-run"], stdout=log, stderr=subprocess.STDOUT,
                             cwd=os.path.dirname(REDUX))
    end = time.time() + timeout
    while time.time() < end:
        if "Pipe cart: listening" in open(LOG, errors="replace").read():
            return f"started (pid {_proc.pid}), link tcp:localhost:{port}"
        if _proc.poll() is not None:
            raise RuntimeError(f"emulator exited: see {LOG}")
        time.sleep(0.2)
    raise RuntimeError(f"emulator did not start listening: see {LOG}")


def stop():
    global _proc
    if not _proc or _proc.poll() is not None:
        _proc = None
        return "not running"
    _proc.terminate()
    try:
        _proc.wait(5)
    except subprocess.TimeoutExpired:
        _proc.kill()
    _proc = None
    return "stopped"


def running():
    return bool(_proc and _proc.poll() is None)
