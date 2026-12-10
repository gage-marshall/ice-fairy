#!/usr/bin/env python3
"""Minimal L2 host client for the PSX-PIO pipe (docs/protocol.md).

Talks to the real board (USB CDC serial port) or the emulator shim (TCP, `pcsx-redux -pipe`).
This is the seed of the host daemon; `smoke` runs the first-light test.

  tools/pipehost.py smoke [--tcp localhost:6698]
"""
import argparse, os, socket, struct, sys, time, zlib

OPS = {0x01: "HELLO", 0x02: "SET_BOOT", 0x03: "PUT_PAGE", 0x04: "DROP_PAGES", 0x05: "RX_PUT", 0x06: "RESET",
       0x07: "IRQ", 0x08: "STATUS", 0x09: "SET_TIMING", 0x10: "CAPTURE", 0x81: "TX_DATA", 0x82: "TTY",
       0x83: "EVENT", 0x84: "CONSOLE_STATE", 0x85: "CAPTURE_DATA", 0x86: "OVERFLOW"}
LICENSE = b"Licensed by Sony Computer Entertainment Inc."


class Link:
    def __init__(self, tcp):
        host, port = tcp.split(":")
        self.s = socket.create_connection((host, int(port)), timeout=5)
        self.buf = b""
        self.seq = 0
        self.on_async = lambda op, payload: None

    def send(self, op, payload=b"", flags=0, seq=0):
        body = struct.pack("<BBHI", op, flags, seq, len(payload)) + payload
        self.s.sendall(b"\xa5\x5a" + body + struct.pack("<I", zlib.crc32(body)))

    def recv_frame(self, timeout=5.0):
        self.s.settimeout(timeout)
        while True:
            i = self.buf.find(b"\xa5\x5a")
            if i >= 0 and len(self.buf) - i >= 12:
                op, flags, seq, n = struct.unpack_from("<BBHI", self.buf, i + 2)
                if len(self.buf) - i >= 14 + n:
                    body = self.buf[i + 2:i + 10 + n]
                    crc, = struct.unpack_from("<I", self.buf, i + 10 + n)
                    self.buf = self.buf[i + 14 + n:]
                    if crc == zlib.crc32(body):
                        return op, flags, seq, body[8:]
                    continue
            data = self.s.recv(65536)
            if not data:
                raise ConnectionError("link closed")
            self.buf += data

    def request(self, op, payload=b""):
        self.seq = (self.seq + 1) & 0xFFFF
        self.send(op, payload, seq=self.seq)
        while True:
            rop, flags, seq, body = self.recv_frame()
            if flags & 1 and seq == self.seq:
                if flags & 2:
                    raise RuntimeError(f"{OPS.get(op, op)} failed")
                return body
            self.on_async(rop, body)


def mips_hello_stage0(msg=b"HELLO FROM PSX\n"):
    """Hand-assembled smoke-test stage 0 (the real one is built with newscc): EVENT, TTY text, EVENT, return."""
    t0, t1, ra = 8, 9, 31
    lui = lambda rt, imm: 0x3C000000 | rt << 16 | imm
    ori = lambda rt, rs, imm: 0x34000000 | rs << 21 | rt << 16 | imm
    sb = lambda rt, off, base: 0xA0000000 | base << 21 | rt << 16 | (off & 0xFFFF)
    sw = lambda rt, off, base: 0xAC000000 | base << 21 | rt << 16 | (off & 0xFFFF)
    code = [lui(t0, 0xBF00), lui(t1, 0x5354), sw(t1, 0x0F10, t0)]        # EVENT = 'ST' 0000: started
    for c in msg:
        code += [ori(t1, 0, c), sb(t1, 0x0F0C, t0)]                       # TTY
    code += [lui(t1, 0x5354), ori(t1, t1, 1), sw(t1, 0x0F10, t0)]       # EVENT = 'ST' 0001: done
    code += [0x03E00008, 0]                                               # jr ra; nop
    img = bytearray(0x800)
    struct.pack_into("<I", img, 0x80, 0xBF000100)                         # pre-boot entry
    img[0x84:0x84 + len(LICENSE)] = LICENSE
    for i, w in enumerate(code):
        struct.pack_into("<I", img, 0x100 + 4 * i, w)
    return bytes(img)


def smoke(link):
    tty = bytearray()
    events = []

    def on_async(op, body):
        if op == 0x82:
            tty.extend(body)
            sys.stdout.write(body.decode(errors="replace")); sys.stdout.flush()
        elif op == 0x83:
            reg, val, t = struct.unpack("<III", body)
            events.append((reg, val, t))
            print(f"[event reg={reg:#06x} value={val:#010x} t={t}us]")
        elif op == 0x84:
            print(f"[console {'running' if body[0] else 'off/reset'}]")
    link.on_async = on_async

    fw, proto, pages, flags = struct.unpack("<IIII", link.request(0x01))
    print(f"HELLO: firmware {fw}, protocol {proto}, {pages} pages, {'emulator' if flags & 1 else 'board'}")
    link.request(0x02, mips_hello_stage0())
    print("SET_BOOT done; pulsing /RESET")
    link.request(0x06, struct.pack("<H", 50))
    deadline = time.time() + 15
    while time.time() < deadline and not any(v == 0x53540001 for _, v, _ in events):
        try:
            op, flags, seq, body = link.recv_frame(timeout=deadline - time.time())
            on_async(op, body)
        except socket.timeout:
            break
    ok = b"HELLO FROM PSX" in tty and any(v == 0x53540001 for _, v, _ in events)
    print("SMOKE TEST", "PASSED" if ok else "FAILED")
    return 0 if ok else 1


PAYLOAD_PAGE0 = 0xB0070000
PAGE = 4096


def payload_pages(image, load_addr, entry):
    """Payload stream = 16-byte header {size, load_addr, entry, 0} + image, cut into 4 KB pages."""
    image = image + b"\0" * (-len(image) % 4)
    stream = struct.pack("<IIII", len(image), load_addr, entry, 0) + image
    stream += b"\0" * (-len(stream) % PAGE)
    return [(PAYLOAD_PAGE0 + i, stream[o:o + PAGE]) for i, o in enumerate(range(0, len(stream), PAGE))]


def boot(link, stage0, payload_out, echo=b"echo through the RX ring\n"):
    sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
    import ecoff
    entry, secs = ecoff.parse(payload_out)
    load = min(v for n, v, sz, d in secs if d is not None and sz)
    image = open(payload_out[:-4] + ".bin", "rb").read()
    tty, events = bytearray(), []

    def on_async(op, body):
        if op == 0x82:
            tty.extend(body); sys.stdout.write(body.decode(errors="replace")); sys.stdout.flush()
        elif op == 0x83:
            reg, val, t = struct.unpack("<III", body)
            events.append(val if reg == 0x0F10 else None)
            if reg == 0x0F10:
                print(f"[event {val:#010x} t={t}us]")
        elif op == 0x84:
            print(f"[console {'running' if body[0] else 'off/reset'}]")
    link.on_async = on_async

    link.request(0x01)
    link.request(0x02, open(stage0, "rb").read())
    pages = payload_pages(image, load, entry)
    for pid, data in pages:
        link.request(0x03, struct.pack("<I", pid) + data)
    print(f"boot image {os.path.getsize(stage0)} B; payload {len(image)} B at {load:#x}, entry {entry:#x}, {len(pages)} page(s)")
    link.request(0x06, struct.pack("<H", 50))

    def wait(cond, secs):
        end = time.time() + secs
        while time.time() < end and not cond():
            try:
                op, flags, seq, body = link.recv_frame(timeout=max(0.01, end - time.time()))
                on_async(op, body)
            except socket.timeout:
                break
        return cond()

    up = wait(lambda: 0x4D4E0001 in events, 20)
    print("takeover:", "OK" if up else "FAILED")
    if not up:
        return 1
    link.request(0x05, echo)
    echoed = wait(lambda: echo in tty, 5)
    print("RX echo:", "OK" if echoed else "FAILED")
    return 0 if echoed else 1


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("cmd", choices=["smoke", "boot"])
    ap.add_argument("--tcp", default="localhost:6698")
    ap.add_argument("--stage0", default="build/psx/stage0.bin")
    ap.add_argument("--payload", default="build/psx/mon0.out", help="linked ECOFF; the .bin beside it is sent")
    a = ap.parse_args()
    link = Link(a.tcp)
    sys.exit(smoke(link) if a.cmd == "smoke" else boot(link, a.stage0, a.payload))


if __name__ == "__main__":
    main()
