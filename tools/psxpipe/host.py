"""Host side of the PSX-PIO pipe: board operations (L2), messages (L3), and the monitor (docs/monitor.md).

One Psx object owns one link. It keeps the console output, board events and monitor messages as they
arrive, streams pages to the board on demand, and exposes the operations the MCP server and the CLI use.
"""
import os
import struct
import threading
import time
import zlib

from .link import Link, LinkError

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
BUILD = os.path.join(ROOT, "build", "psx")

PAGE = 4096
PAYLOAD_PAGE0 = 0xB0070000      # stage 0 loads the monitor from here
DATA_PAGE0 = 0x10000000         # bulk streams (EXEs, pokes) start here
HOSTCALL = 0x03F0000D           # break 1008: an SDK host call (psx/sdk/host.s)
HOST_PAGE = 0x48430000          # staged while files are served: the SDK maps it to see that (psx/sdk/host.c)
HOST_DATA0 = 0x48440000         # pages for host-call reads too big for one poke
HC_OPEN, HC_CLOSE, HC_READ, HC_WRITE, HC_SEEK = 1, 2, 3, 4, 5
RING = 1024

# L3 / monitor message types (psx/mon/mon.h)
MON_HELLO, MON_ACK, MON_DATA, MON_STOP, MON_EXEC = 0x0400, 0x0401, 0x0402, 0x0403, 0x0404
MON_PING, MON_PEEK, MON_POKE, MON_POKE_PAGES = 0x0410, 0x0411, 0x0412, 0x0413
MON_HALT, MON_CONT, MON_REGS, MON_SETREG, MON_VRAM, MON_BREAK = 0x0415, 0x0416, 0x0417, 0x0418, 0x0419, 0x041A
MON_DISCBOOT = 0x041B
STOP_REASONS = {1: "halted", 2: "break instruction", 3: "crash", 4: "hardware breakpoint", 5: "registers"}
ACK_ERRORS = {1: "a page never arrived", 2: "not a valid PS-X EXE", 3: "a program is running (reset first)",
              4: "no program is stopped", 5: "unknown command",
              6: "disc boot: no disc, the drive never judged it, or a read failed",
              7: "disc boot: no regional unlock made the drive read the disc",
              8: "disc boot: the boot file is not in the disc's root directory"}
EV_STAGE0 = {0x53540000: "stage 0 started", 0x53540001: "stage 0 done", 0x535400F0: "stage 0: no board",
             0x535400F1: "stage 0: payload page missing", 0x535400F2: "stage 0: bad payload header",
             0x4D4E0001: "monitor up"}

REG_NAMES = ["reason", "at", "v0", "v1", "a0", "a1", "a2", "a3", "t0", "t1", "t2", "t3", "t4", "t5", "t6", "t7",
             "s0", "s1", "s2", "s3", "s4", "s5", "s6", "s7", "t8", "t9", "k0", "k1", "gp", "sp", "fp", "ra",
             "hi", "lo", "epc", "cause", "sr", "badvaddr"]
EXC_CODES = {0: "interrupt", 4: "address error (load/fetch)", 5: "address error (store)", 6: "bus error (fetch)",
             7: "bus error (data)", 8: "syscall", 9: "break", 10: "reserved instruction", 11: "coprocessor unusable",
             12: "arithmetic overflow"}


class PsxError(Exception):
    pass


class Stop:
    def __init__(self, reason, frame):
        self.reason = reason
        self.regs = dict(zip(REG_NAMES, frame))

    def describe(self):
        r = self.regs
        code = (r["cause"] >> 2) & 31
        lines = [f"{STOP_REASONS.get(self.reason, self.reason)} at pc={r['epc']:08x}"
                 f" (cause: {EXC_CODES.get(code, code)}{', in branch delay slot' if r['cause'] >> 31 else ''})"]
        if code in (4, 5, 6, 7):
            lines.append(f"bad address: {r['badvaddr']:08x}")
        names = REG_NAMES[1:32]
        for i in range(0, len(names), 4):
            lines.append("  ".join(f"{n:>3}={r[n]:08x}" for n in names[i:i + 4]))
        lines.append(f" hi={r['hi']:08x}   lo={r['lo']:08x}   sr={r['sr']:08x}  cause={r['cause']:08x}")
        return "\n".join(lines)


class Psx:
    def __init__(self, url):
        self.url = url
        self.link = None
        self._cv = threading.Condition()
        self.tty = bytearray()          # unread console output
        self.log = bytearray()          # all console output this session
        self.events = []                # (reg, value, time_us)
        self.console_running = None
        self.monitor = None             # MON_HELLO payload once up
        self.stops = []                 # monitor STOPs not yet consumed
        self.last_stop = None
        self._msgs = []                 # L3 messages (type, tag, payload) waiting for a reader
        self._stream = bytearray()
        self._rx_head = 0               # bytes we have put in the RX ring
        self._rx_tail = 0               # what the PSX has consumed (from RX_TAIL events)
        self._tag = 0
        self._streams = {}              # first page id -> data, staged on demand
        self._staged = set()
        self._feed_lock = threading.Lock()      # one _feed at a time
        self._feed_cv = threading.Condition()
        self._feed_req = None           # the newest page request not yet fed
        self._feeder = None
        self.capacity = 96
        self.board = None
        self.started = False            # a program has been started since the last reset
        self._capture = {}
        self.overflows = 0
        self._send_lock = threading.Lock()
        self.host_root = None           # host files: the directory served (serve_files)
        self._hc_q = []                 # host-call STOPs waiting for the worker
        self._hc_thread = None
        self._hc_files = {}             # fd -> open file
        self._hc_pcs = set()            # pcs seen to hold the host-call break
        self._hc_lock = threading.Lock()    # a host call's result and continue vs. a halt
        self._halt_tag = 0              # a HALT in flight: a host call answers it instead of continuing
        self.hostcalls = {"calls": 0, "seconds": 0.0, "read": 0, "written": 0, "errors": 0}

    # ---------------------------------------------------------------------------------- link

    def connect(self):
        if self.link and self.link.alive:
            return
        self.link = Link(self.url, self._on_async)
        fw, proto, pages, flags = struct.unpack("<IIII", self.link.request(0x01)[:16])
        self.capacity = pages
        self.board = {"firmware": fw, "protocol": proto, "pages": pages, "emulator": bool(flags & 1),
                      "chip": "emulator" if flags & 1 else "RP2040" if flags & 2 else "RP2350"}
        self.link.request(0x04, struct.pack("<I", HOST_PAGE))      # a marker left by a host that went away

    def close(self):
        if self.link:
            if self.host_root:
                try:
                    self.stop_serving()
                except (PsxError, LinkError, OSError):
                    pass
            self.link.close()
        self.link = None

    def _on_async(self, op, body):
        with self._cv:
            if op == 0x82:                                  # TTY
                text = body.replace(b"\r", b"")
                self.tty += text
                self.log += text
            elif op == 0x81:                                # STREAM bytes: L3 messages
                self._stream += body
                self._parse_stream()
            elif op == 0x83:                                # EVENT
                reg, val, t = struct.unpack("<III", body)
                self.events.append((reg, val, t))
                if reg == 0x0F04:
                    self._rx_tail = val
                elif reg in (0x0F00, 0x80000F00):           # page request/miss: keep the stream ahead
                    self._request_feed(val)
            elif op == 0x85:                                # CAPTURE_DATA: u32 offset, samples
                off = struct.unpack_from("<I", body)[0]
                self._capture[off] = body[4:]
            elif op == 0x86:
                self.overflows = struct.unpack("<I", body[:4])[0]
            elif op == 0x84:
                self.console_running = bool(body[0])
                if not body[0]:
                    self.monitor = None
            self._cv.notify_all()

    def _parse_stream(self):
        while len(self._stream) >= 8:
            typ, tag, n = struct.unpack_from("<HHI", self._stream)
            total = 8 + n + (-n % 4)
            if len(self._stream) < total:
                return
            payload = bytes(self._stream[8:8 + n])
            del self._stream[:total]
            if typ == MON_HELLO:
                self.monitor = dict(zip(("version", "base", "end"), struct.unpack("<III", payload[:12])))
            elif typ == MON_STOP:
                vals = struct.unpack("<" + "I" * (len(payload) // 4), payload)
                stop = Stop(vals[0], vals[1:])
                if vals[0] == 2 and self.host_root:
                    self._hc_q.append((stop, tag, payload))     # maybe a host call: the worker decides
                    if self._hc_thread is None:
                        self._hc_thread = threading.Thread(target=self._hc_loop, daemon=True)
                        self._hc_thread.start()
                    continue
                if vals[0] != 5:                            # a REGS reply is an answer, not a stop
                    self.last_stop = stop
                    self.stops.append(stop)
            self._msgs.append((typ, tag, payload))

    def wait(self, cond, timeout):
        end = time.time() + timeout
        with self._cv:
            while not cond():
                left = end - time.time()
                if left <= 0:
                    return False
                self._cv.wait(left)
            return True

    # ---------------------------------------------------------------------------------- pages

    def _put_page(self, pid, data):
        if pid in self._staged:
            return
        if len(self._staged) >= self.capacity:
            raise PsxError("board page store full")
        self.link.request(0x03, struct.pack("<I", pid) + data.ljust(PAGE, b"\0"))
        self._staged.add(pid)

    def _drop(self, ids):
        ids = [i for i in ids if i in self._staged]
        for i in range(0, len(ids), 256):
            self.link.request(0x04, struct.pack(f"<{len(ids[i:i + 256])}I", *ids[i:i + 256]))
        self._staged.difference_update(ids)

    def _request_feed(self, pid):
        """A page request or miss came in (link reader thread): hand it to the one feeder thread. The monitor
        repeats a miss every ~19 ms; only the newest request matters, so a burst costs one _feed."""
        with self._feed_cv:
            self._feed_req = pid
            self._feed_cv.notify()
            if self._feeder is None:
                self._feeder = threading.Thread(target=self._feeder_loop, daemon=True)
                self._feeder.start()

    def _feeder_loop(self):
        while True:
            with self._feed_cv:
                while self._feed_req is None:
                    self._feed_cv.wait()
                pid, self._feed_req = self._feed_req, None
            try:
                self._feed(pid)
            except (PsxError, LinkError, OSError):
                pass

    def _feed(self, pid):
        """A page was requested: stage it and as many after it as the board has room for; drop the pages
        behind it (pid - 1 stays, in case the monitor asks for it again)."""
        with self._feed_lock:
            for first, data in list(self._streams.items()):
                npages = (len(data) + PAGE - 1) // PAGE
                if first <= pid < first + npages:
                    self._drop([p for p in range(first, pid - 1)])
                    others = sum(1 for p in self._staged if not first <= p < first + npages)
                    window = max(1, self.capacity - others - 1)
                    for p in range(pid, min(first + npages, pid + window)):
                        try:
                            self._put_page(p, data[(p - first) * PAGE:(p - first + 1) * PAGE])
                        except (PsxError, LinkError):
                            break
                    return

    def stream(self, first, data):
        """Make `data` available as pages first, first+1, ...: staged now as far as room allows, the rest on demand."""
        self._streams[first] = data
        self._feed(first)

    def end_stream(self, first):
        with self._feed_lock:                       # else a late page request could re-stage it, stale
            data = self._streams.pop(first, b"")
            self._drop(list(range(first, first + (len(data) + PAGE - 1) // PAGE)))

    # ---------------------------------------------------------------------------------- L3

    def send(self, typ, payload=b""):
        with self._send_lock:                       # the host-call worker sends too
            self._tag = self._tag % 0xFFFF + 1
            tag = self._tag
            msg = struct.pack("<HHI", typ, tag, len(payload)) + payload
            msg += b"\0" * (-len(msg) % 4)
            if len(msg) > RING:
                raise PsxError("message too large for the RX ring")
            if not self.wait(lambda: RING - (self._rx_head - self._rx_tail) >= len(msg), 5):
                raise PsxError("the PSX is not draining the RX ring (monitor not running, or the program masked it)")
            self.link.request(0x05, msg)
            self._rx_head += len(msg)
            return tag

    def take(self, pred, timeout, what="a reply from the monitor"):
        """Remove and return the first L3 message matching pred, waiting up to timeout."""
        found = []

        def match():
            for m in self._msgs:
                if pred(m):
                    self._msgs.remove(m)
                    found.append(m)
                    return True
            return False
        if not self.wait(match, timeout):
            raise PsxError(f"timed out waiting for {what}")
        return found[0]

    def call(self, typ, payload=b"", timeout=5.0, expect=MON_ACK):
        """Send a monitor request; return (type, payload) of its reply. A non-zero ACK status raises."""
        tag = self.send(typ, payload)
        t, _, body = self.take(lambda m: m[1] == tag and m[0] in (expect, MON_ACK), timeout)
        if t == MON_ACK and typ != MON_PING:
            code = struct.unpack("<I", body[:4])[0]
            if code:
                raise PsxError(ACK_ERRORS.get(code, f"monitor error {code}"))
        return t, body

    # ---------------------------------------------------------------------------------- console control

    def read_tty(self, clear=True):
        with self._cv:
            out = self.tty.decode(errors="replace")
            if clear:
                self.tty.clear()
            return out

    def reset(self, wait_monitor=True, timeout=15):
        self.connect()
        with self._cv:
            self.monitor = None
            self._msgs.clear()
            self._stream.clear()
            self.stops.clear()
            self._rx_head = self._rx_tail = 0
        self.link.request(0x06, struct.pack("<H", 50))
        self.started = False
        self._hc_reset()
        if wait_monitor and not self.wait(lambda: self.monitor is not None, timeout):
            stage = [EV_STAGE0[v] for r, v, t in self.events[-8:] if r == 0x0F10 and v in EV_STAGE0]
            raise PsxError("the monitor did not come up after reset"
                           + (f" (last: {stage[-1]})" if stage else " (stage 0 never ran: is a boot image loaded?)"))
        self._rx_head = self._rx_tail = 0
        with self._cv:
            for r, v, t in reversed(self.events):
                if r == 0x0F04:
                    self._rx_head = self._rx_tail = v
                    break
        return self.monitor

    def load_monitor(self, stage0=None, monitor=None):
        """Upload stage 0 and the monitor image (they stay on the board across resets), then reset into it."""
        import sys
        sys.path.insert(0, os.path.join(ROOT, "tools"))
        import ecoff
        self.connect()
        stage0 = stage0 or os.path.join(BUILD, "stage0.bin")
        monitor = monitor or os.path.join(BUILD, "mon.out")
        entry, secs = ecoff.parse(monitor)
        load = min(v for n, v, sz, d in secs if d is not None and sz)
        image = open(monitor[:-4] + ".bin", "rb").read()
        image += b"\0" * (-len(image) % 4)
        self.link.request(0x02, open(stage0, "rb").read())
        payload = struct.pack("<IIII", len(image), load, entry, 0) + image
        self._drop([p for p in self._staged if p >> 16 == PAYLOAD_PAGE0 >> 16])
        for i in range(0, len(payload), PAGE):
            self._put_page(PAYLOAD_PAGE0 + i // PAGE, payload[i:i + PAGE])
        return self.reset()

    def ensure_monitor(self):
        self.connect()
        if self.monitor is None:
            if not any(p >> 16 == PAYLOAD_PAGE0 >> 16 for p in self._staged):
                return self.load_monitor()
            return self.reset()
        return self.monitor

    # ---------------------------------------------------------------------------------- host files

    def serve_files(self, root):
        """Serve host calls (psx/sdk/host.h) from directory `root`, created if missing: stage the marker page
        the SDK looks for. Calls are served by a worker thread for as long as this object stays connected."""
        self.connect()
        os.makedirs(root, exist_ok=True)
        self.host_root = os.path.abspath(root)
        self.link.request(0x03, struct.pack("<I", HOST_PAGE) + struct.pack("<II", 0x54534F48, 1).ljust(PAGE, b"\0"))
        self._staged.add(HOST_PAGE)                 # it takes a slot: the stream feeder counts it

    def stop_serving(self):
        self.link.request(0x04, struct.pack("<I", HOST_PAGE))
        self._staged.discard(HOST_PAGE)
        self.host_root = None
        self._hc_reset()

    def _hc_reset(self):
        for f in self._hc_files.values():
            f.close()
        self._hc_files.clear()
        self._hc_pcs.clear()

    def _hc_loop(self):
        while True:
            with self._cv:
                while not self._hc_q:
                    self._cv.wait()
                stop, tag, payload = self._hc_q.pop(0)
            try:
                handled = self._hostcall(stop, payload)
            except (PsxError, LinkError, OSError):
                handled = False
            if not handled:                         # a real break (or the host call failed): report it
                self._publish_stop(stop, tag, payload)

    def _publish_stop(self, stop, tag, payload):
        with self._cv:
            self.last_stop = stop
            self.stops.append(stop)
            if tag:                                 # the answer to a HALT
                self._msgs.append((MON_STOP, tag, payload))
            self._cv.notify_all()

    def _hostcall(self, stop, payload):
        """Serve a host call, if it is one. The link drops a reply now and then, so each step is retried; no
        step is done twice: a read that failed puts its file position back, a write happens only after its
        data has arrived, and setting v0 or continuing again is harmless."""
        r = stop.regs
        pc = r["epc"]
        if r["cause"] >> 31:
            return False
        for attempt in range(4):
            try:
                if pc not in self._hc_pcs:
                    if struct.unpack("<I", self.peek(pc, 4))[0] != HOSTCALL:
                        return False
                    self._hc_pcs.add(pc)
                break
            except (PsxError, LinkError):
                if attempt == 3:
                    raise
        t0 = time.time()
        for attempt in range(4):
            try:
                v = self._hc_serve(r["a0"], r["a1"], r["a2"], r["a3"])
                break
            except OSError:
                v = -1
                break
            except (PsxError, LinkError):
                if attempt == 3:
                    v = -1                          # give the program an error rather than leave it stopped
        if v < 0:
            self.hostcalls["errors"] += 1
        for attempt in range(4):
            try:
                self._hc_finish(stop, payload, v)
                break
            except (PsxError, LinkError):
                if attempt == 3:
                    raise
        self.hostcalls["calls"] += 1
        self.hostcalls["seconds"] += time.time() - t0
        return True

    def _hc_finish(self, stop, payload, v):
        with self._hc_lock:
            if self._halt_tag:                      # halted meanwhile: stay stopped, after the call, as its answer
                self.call(MON_SETREG, struct.pack("<II", REG_NAMES.index("v0"), v & 0xFFFFFFFF))
                self._publish_stop(stop, self._halt_tag, payload)
            else:
                tags = (self.send(MON_SETREG, struct.pack("<II", REG_NAMES.index("v0"), v & 0xFFFFFFFF)),
                        self.send(MON_CONT))        # back to back: the monitor takes both in one pass
                try:
                    for tag in tags:
                        self.take(lambda m: m[1] == tag and m[0] == MON_ACK, 5)
                except PsxError:
                    # A reply lost, or a request? Only resend if still stopped at this break: setting v0 once
                    # the program runs on would write the frame of whatever interrupt answers.
                    st = self.regs().regs
                    if (st["cause"] >> 2) & 31 == 9 and st["epc"] == stop.regs["epc"]:
                        raise

    def _hc_path(self, addr):
        name = self.peek(addr, 128).split(b"\0")[0].decode("ascii", "replace")
        parts = name.split("/")
        if not name or name.startswith("/") or any(p in ("", ".", "..") or "\\" in p for p in parts):
            return None
        return os.path.join(self.host_root, *parts)

    def _hc_serve(self, op, a, b, c):
        sign = lambda v: v - (1 << 32) if v & 0x80000000 else v
        if op == HC_OPEN:
            path = self._hc_path(a)
            if path is None or b > 3:
                return -1
            if b != 0:
                os.makedirs(os.path.dirname(path), exist_ok=True)
            if b == 3 and not os.path.exists(path):
                open(path, "wb").close()
            f = open(path, ("rb", "wb", "ab", "r+b")[b])
            fd = next(i for i in range(1, 1 << 16) if i not in self._hc_files)
            self._hc_files[fd] = f
            return fd
        f = self._hc_files.get(a)
        if f is None:
            return -1
        if op == HC_CLOSE:
            self._hc_files.pop(a).close()
            return 0
        if op == HC_READ:
            pos = f.tell()
            data = f.read(max(0, sign(c)))
            try:
                self._hc_poke(b, data)
            except (PsxError, LinkError):
                f.seek(pos)                         # retried: read the same bytes again
                raise
            self.hostcalls["read"] += len(data)
            return len(data)
        if op == HC_WRITE:
            n = max(0, sign(c))
            f.write(self.peek(b, n) if n else b"")
            f.flush()
            self.hostcalls["written"] += n
            return n
        if op == HC_SEEK:
            return f.seek(sign(b), c if c in (0, 1, 2) else 0)
        return -1

    def _hc_poke(self, addr, data):
        if len(data) <= 3000:                       # through the ring; pages cost ~8 ms however few bytes
            if data:
                self.poke(addr, data)
            return
        self.stream(HOST_DATA0, data)
        try:
            self.call(MON_POKE_PAGES, struct.pack("<III", addr, HOST_DATA0, len(data)), timeout=5 + len(data) / 100000)
        finally:
            self.end_stream(HOST_DATA0)

    # ---------------------------------------------------------------------------------- monitor operations

    def run_exe(self, path, settle=1.0):
        """Reset into a fresh monitor (if a program ran before), stream the PS-X EXE, start it."""
        data = open(path, "rb").read()
        if data[:8] != b"PS-X EXE":
            raise PsxError(f"{path}: not a PS-X EXE")
        return self._start(MON_EXEC, data, settle)

    def disc_boot(self, loader=None, settle=1.0, log=False):
        """Reset into a fresh monitor (if a program ran before), then boot the disc in the drive past the
        shell's licence check: the monitor runs the loader (build/psx/discboot.bin), which unlocks the drive,
        reads SYSTEM.CNF and starts its EXE. Returns the EXE's pc. log=True runs discboot_log.bin instead,
        which records every CD command; read it back with discboot_log()."""
        name = "build/psx/discboot_log.bin" if log else "build/psx/discboot.bin"
        data = open(loader or os.path.join(ROOT, name), "rb").read()
        self._log_from = len(self.events)
        return self._start(MON_DISCBOOT, data, settle, timeout=120)

    CD_NAMES = {0x01: "GetStat", 0x02: "Setloc", 0x06: "ReadN", 0x09: "Pause", 0x0A: "Init", 0x0E: "Setmode",
                0x1A: "GetID", **{0x50 + i: f"Unlock{i}" for i in range(7)}}

    def discboot_log(self):
        """The log of the last disc_boot(log=True) as text lines: each CD command with its first reply
        (INT type and bytes), GetID's verdict, unlock attempts and sector reads; repeats are folded."""
        ev = [v for r, v, t in self.events[getattr(self, "_log_from", 0):] if r == 0x0F10 and v >> 24 in
              (0xC0, 0xC1, 0xD0, 0xD1, 0xD2, 0xD3, 0xF0, 0xA0, 0xA1, 0xA2, 0xA3, 0xEE)]
        b = lambda v: ((v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF)
        nxt = lambda i, k: b(ev[i + 1]) if i + 1 < len(ev) and ev[i + 1] >> 24 == k else (0, 0, 0)
        lines, i = [], 0
        while i < len(ev):
            v = ev[i]; k = v >> 24; x, y, z = b(v); i += 1
            if k == 0xC0:
                r1 = nxt(i - 1, 0xC1)
                if i < len(ev) and ev[i] >> 24 == 0xC1:
                    i += 1
                s = f"{self.CD_NAMES.get(x, f'cmd {x:#04x}'):8s} -> INT{y >> 4} stat {z:02x}" + (
                    f" err {r1[0]:02x}" if y >> 4 == 5 else "")
            elif k == 0xD0:
                r1, r2, r3 = nxt(i - 1, 0xD1), nxt(i, 0xD2), nxt(i + 1, 0xD3)
                while i < len(ev) and ev[i] >> 24 in (0xD1, 0xD2, 0xD3):
                    i += 1
                s = (f"  GetID verdict: INT{x} ({y} bytes) {z:02x} {r1[0]:02x} {r1[1]:02x} {r1[2]:02x} "
                     f"{bytes(c for c in r2 + r3[:1] if 32 <= c < 127)!r}")
            elif k == 0xF0:
                s = f"--- unlock attempt {x + 1}: {['of America', '(Europe)', 'Inc.'][x]!r} ---"
            elif k == 0xA0:
                s = f"read at {x:02x}:{y:02x}:{z:02x}"
            elif k == 0xA1:
                s = f"  read stopped: INT{x} stat {y:02x} err {z:02x}"
            elif k == 0xA2:
                s = f"  dropped sector {x:02x}:{y:02x}:{z:02x} (not the one asked for)"
            elif k == 0xA3:
                s = f"  read {'ok' if (x << 8 | y) == 0 else 'FAILED'}" + (f", {z} stale sectors dropped" if z else "")
            elif k == 0xEE:
                code = x << 16 | y << 8 | z
                s = "loader returned " + ("ok" if code == 0 else ACK_ERRORS.get(code, f"error {code}"))
            else:
                continue
            if lines and lines[-1][0] == s:
                lines[-1][1] += 1
            else:
                lines.append([s, 1])
        return [s + (f"  (x{n})" if n > 1 else "") for s, n in lines]

    def _start(self, typ, data, settle, timeout=None):
        self.ensure_monitor()
        if self.started:
            self.reset()
        self.read_tty()
        self.stream(DATA_PAGE0, data)
        try:
            args = (DATA_PAGE0,) if typ == MON_EXEC else (DATA_PAGE0, len(data))
            tag = self.send(typ, struct.pack(f"<{len(args)}I", *args))
            _, _, body = self.take(lambda m: m[1] == tag and m[0] == MON_ACK, 10)
            if struct.unpack("<I", body[:4])[0]:
                raise PsxError(ACK_ERRORS.get(struct.unpack("<I", body[:4])[0], "exec refused"))
            t, _, body = self.take(lambda m: m[0] == MON_EXEC or (m[1] == tag and m[0] == MON_ACK),
                                   timeout or 30 + len(data) / 200000, "the program to start")
            if t == MON_ACK:
                raise PsxError(ACK_ERRORS.get(struct.unpack("<I", body[:4])[0], "load failed"))
            pc = struct.unpack("<I", body[:4])[0]
        finally:
            self.end_stream(DATA_PAGE0)
        self.started = True
        time.sleep(settle)
        return pc

    def peek(self, addr, length):
        _, body = self.call(MON_PEEK, struct.pack("<II", addr, length), expect=MON_DATA,
                            timeout=5 + length / 100000)
        return body[:length]

    def poke(self, addr, data):
        for off in range(0, len(data), 1000):
            chunk = data[off:off + 1000]
            self.call(MON_POKE, struct.pack("<I", addr + off) + chunk)

    def halt(self, timeout=3.0):
        self.stops.clear()
        with self._hc_lock:                         # not between a host call's result and its continue
            tag = self.send(MON_HALT)
            self._halt_tag = tag
        try:
            t, _, body = self.take(lambda m: m[1] == tag and m[0] in (MON_STOP, MON_ACK), timeout)
        finally:
            self._halt_tag = 0
        if t == MON_ACK and struct.unpack("<I", body[:4])[0]:
            raise PsxError(ACK_ERRORS.get(struct.unpack("<I", body[:4])[0], "halt refused"))
        return self.last_stop

    def cont(self):
        self.stops.clear()
        self.call(MON_CONT)

    def regs(self):
        """The stopped program's registers (or, while it runs, those of the interrupt that answered)."""
        _, body = self.call(MON_REGS, expect=MON_STOP)
        vals = struct.unpack("<" + "I" * (len(body) // 4), body)
        return Stop(vals[0], vals[1:])

    def set_reg(self, name, value):
        idx = REG_NAMES.index(name)
        self.call(MON_SETREG, struct.pack("<II", idx, value & 0xFFFFFFFF))

    def break_at(self, addr):
        self.call(MON_BREAK, struct.pack("<I", addr))

    def wait_stop(self, timeout):
        if self.wait(lambda: self.stops, timeout):
            with self._cv:
                return self.stops.pop(0)
        return None

    def vram(self, x, y, w, h):
        _, body = self.call(MON_VRAM, struct.pack("<II", (y << 16) | x, (h << 16) | w), expect=MON_DATA,
                            timeout=10)
        return body[:w * h * 2]

    def screenshot_png(self, x=0, y=0, w=320, h=240):
        return vram_to_png(self.vram(x, y, w, h), w, h)


# ---------------------------------------------------------------------------------- logic analyzer

SYS_HZ = 250_000_000
PINS = None


def _pins():
    global PINS
    if PINS is None:
        import sys
        sys.path.insert(0, os.path.join(ROOT, "tools"))
        import gen
        PINS = gen.GPIO_MAP
    return PINS


def capture(psx, trigger="now", samples=8192, divider=4, timeout=10, reset=False):
    """Run the board's logic analyzer. Returns a list of raw bank-0 samples (one per divider/250 MHz).
    reset=True pulses /RESET once the analyzer is armed, so a 'cs0' or 'reset' trigger catches the boot."""
    trig = {"now": 0, "cs0": 1, "reset": 2}[trigger]
    psx.connect()
    if psx.board.get("emulator"):
        raise PsxError("the emulator shim has no logic analyzer: this needs the board")
    with psx._cv:
        psx._capture.clear()
    psx.link.request(0x10, struct.pack("<BII", trig, samples, divider))
    if reset:
        psx.link.request(0x06, struct.pack("<H", 50))
    if not psx.wait(lambda: sum(len(v) for v in psx._capture.values()) >= samples * 4, timeout):
        got = sum(len(v) for v in psx._capture.values()) // 4
        raise PsxError(f"capture incomplete: {got}/{samples} samples (trigger never fired?)")
    raw = b"".join(psx._capture[k] for k in sorted(psx._capture))
    return list(struct.unpack(f"<{samples}I", raw[:samples * 4]))


def decode(sample):
    g = _pins()
    bit = lambda name: (sample >> g[name]) & 1
    addr = sum(bit(f"A{i}") << i for i in range(13))
    data = sum(bit(f"D{i}") << i for i in range(8))
    return addr, data, {n: bit(n) for n in ("/CS0", "/RD", "/WR0", "/RESET", "/IRQ10")}


def write_vcd(samples, divider, path):
    ns = 1e9 * divider / SYS_HZ
    lines = ["$timescale 1ps $end", "$scope module psx $end"]
    sigs = [("/CS0", "c", 1), ("/RD", "r", 1), ("/WR0", "w", 1), ("/RESET", "x", 1), ("/IRQ10", "i", 1),
            ("A", "a", 13), ("D", "d", 8)]
    for name, ident, width in sigs:
        lines.append(f"$var wire {width} {ident} {name.replace('/', 'n')} $end")
    lines += ["$upscope $end", "$enddefinitions $end"]
    prev = {}
    for t, s in enumerate(samples):
        addr, data, b = decode(s)
        vals = {"c": b["/CS0"], "r": b["/RD"], "w": b["/WR0"], "x": b["/RESET"], "i": b["/IRQ10"], "a": addr, "d": data}
        changes = []
        for name, ident, width in sigs:
            v = vals[ident]
            if prev.get(ident) != v:
                changes.append(f"{v}{ident}" if width == 1 else f"b{v:b} {ident}")
                prev[ident] = v
        if changes:
            lines.append(f"#{int(t * ns * 1000)}")
            lines += changes
    open(path, "w").write("\n".join(lines) + "\n")


def summarize(samples, divider, boot=None):
    """Bus cycles to the window (/CS0 low) with their strobe widths, from a capture. With `boot` (the boot
    image bytes), every read below 0x800 is checked against what the board should have served."""
    ns = 1e9 * divider / SYS_HZ
    cycles, start, kind, first = [], None, None, None
    for t, s in enumerate(samples):
        addr, data, b = decode(s)
        active = not b["/CS0"] and (not b["/RD"] or not b["/WR0"])
        if active and start is None:
            start, kind, first = t, "R" if not b["/RD"] else "W", (addr, data)
        elif not active and start is not None:
            a, d = decode(samples[t - 1])[:2]
            cycles.append((start * ns, kind, a, d, (t - start) * ns))
            start = None
    out = [f"{len(samples)} samples at {ns:.0f} ns ({len(samples) * ns / 1000:.1f} us); {len(cycles)} window bus cycles"]
    for k in ("R", "W"):
        w = [c[4] for c in cycles if c[1] == k]
        if w:
            out.append(f"  {'reads ' if k == 'R' else 'writes'}: {len(w)}, strobe {min(w):.0f}-{max(w):.0f} ns")
    if boot is not None:
        checked = [c for c in cycles if c[1] == "R" and c[2] < 0x800]
        bad = [c for c in checked if c[3] != (boot[c[2]] if c[2] < len(boot) else 0)]
        out.append(f"  boot image check: {len(checked) - len(bad)}/{len(checked)} reads served correctly"
                   + "".join(f"\n    BAD {c[2]:04x}: read {c[3]:02x}, expected "
                             f"{boot[c[2]] if c[2] < len(boot) else 0:02x}" for c in bad[:12]))
    for c in cycles[:24]:
        out.append(f"  {c[0] / 1000:9.3f} us  {c[1]} {c[2]:04x} = {c[3]:02x}  ({c[4]:.0f} ns)")
    return "\n".join(out)


def vram_to_png(pix, w, h):
    """15-bit PSX pixels (R bits 0-4, G 5-9, B 10-14) -> PNG bytes."""
    rows = bytearray()
    for yy in range(h):
        rows.append(0)
        for xx in range(w):
            p = pix[2 * (yy * w + xx)] | pix[2 * (yy * w + xx) + 1] << 8
            r, g, b = p & 31, (p >> 5) & 31, (p >> 10) & 31
            rows += bytes(((r << 3) | (r >> 2), (g << 3) | (g >> 2), (b << 3) | (b >> 2)))

    def chunk(t, d):
        return struct.pack(">I", len(d)) + t + d + struct.pack(">I", zlib.crc32(t + d))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(bytes(rows))) + chunk(b"IEND", b""))
