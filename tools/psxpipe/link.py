"""L2 link to the board (docs/protocol.md): framing, request/reply, and a reader thread.

    Link("tcp:localhost:6698")          the emulator shim (pcsx-redux -pipe)
    Link("serial:/dev/cu.usbmodem1101") the RP2350 board (USB CDC)
"""
import socket
import struct
import threading
import zlib

OP_NAMES = {0x01: "HELLO", 0x02: "SET_BOOT", 0x03: "PUT_PAGE", 0x04: "DROP_PAGES", 0x05: "RX_PUT", 0x06: "RESET",
            0x07: "IRQ", 0x08: "STATUS", 0x09: "SET_TIMING", 0x10: "CAPTURE", 0x81: "TX_DATA", 0x82: "TTY",
            0x83: "EVENT", 0x84: "CONSOLE_STATE", 0x85: "CAPTURE_DATA", 0x86: "OVERFLOW"}


class LinkError(Exception):
    pass


def find_board():
    """The serial port of a connected PSX-PIO board (USB product string "PSX-PIO pipe")."""
    from serial.tools import list_ports
    ports = [p.device for p in list_ports.comports() if (p.product or "").startswith("PSX-PIO")]
    if not ports:
        raise LinkError("no PSX-PIO board found on USB (is it plugged in and flashed? PSX_LINK=serial:/dev/cu.usbmodem...)")
    return ports[0]


class Link:
    def __init__(self, url, on_async):
        kind, _, rest = url.partition(":")
        if kind == "tcp":
            host, _, port = rest.rpartition(":")
            self._sock = socket.create_connection((host or "localhost", int(port)), timeout=5)
            self._sock.settimeout(None)
            self._read = lambda: self._sock.recv(65536)
            self._write = self._sock.sendall
            self._close = self._sock.close
        elif kind == "serial":
            import serial  # pyserial
            if rest in ("", "auto"):
                rest = find_board()
            self._ser = serial.Serial(rest, 115200, timeout=0.05)
            self._read = self._serial_read
            self._write = self._ser.write
            self._close = self._ser.close
        else:
            raise LinkError(f"unknown link {url!r} (tcp:HOST:PORT or serial:DEVICE)")
        self.url = url
        self.on_async = on_async
        self._seq = 0
        self._pending = {}              # seq -> [event, flags, body]
        self._lock = threading.Lock()
        self._wlock = threading.Lock()
        self.alive = True
        self._thread = threading.Thread(target=self._reader, daemon=True)
        self._thread.start()

    def _serial_read(self):
        """Whatever has arrived, as soon as anything has. read(n) waits for all n bytes or the timeout, so
        read(65536) held every reply for the full 50 ms: a request/reply round trip cost 53 ms, and a 4 KB
        page upload ran at 74 KB/s. The timeout only bounds the wait for the first byte (so close() is noticed)."""
        data = self._ser.read(1)
        n = self._ser.in_waiting
        return data + self._ser.read(n) if n else data

    def close(self):
        self.alive = False
        try:
            self._close()
        except OSError:
            pass

    def send(self, op, payload=b"", flags=0, seq=0):
        body = struct.pack("<BBHI", op, flags, seq, len(payload)) + payload
        with self._wlock:
            self._write(b"\xa5\x5a" + body + struct.pack("<I", zlib.crc32(body)))

    def request(self, op, payload=b"", timeout=5.0):
        with self._lock:
            self._seq = self._seq % 0xFFFF + 1
            seq = self._seq
            slot = self._pending[seq] = [threading.Event(), 0, b""]
        self.send(op, payload, seq=seq)
        if not slot[0].wait(timeout):
            self._pending.pop(seq, None)
            raise LinkError(f"{OP_NAMES.get(op, hex(op))}: no reply from the board within {timeout}s")
        if slot[1] & 2:
            raise LinkError(f"{OP_NAMES.get(op, hex(op))}: the board refused it")
        return slot[2]

    def _reader(self):
        buf = b""
        while self.alive:
            try:
                data = self._read()
            except OSError:
                break
            if not data:
                if self.url.startswith("tcp"):
                    break               # peer closed
                continue
            buf += data
            while True:
                i = buf.find(b"\xa5\x5a")
                if i < 0:
                    buf = buf[-1:]
                    break
                if len(buf) - i < 10:
                    buf = buf[i:]
                    break
                op, flags, seq, n = struct.unpack_from("<BBHI", buf, i + 2)
                if len(buf) - i < 14 + n:
                    buf = buf[i:]
                    break
                body = buf[i + 2:i + 10 + n]
                crc, = struct.unpack_from("<I", buf, i + 10 + n)
                if crc != zlib.crc32(body):
                    buf = buf[i + 2:]
                    continue
                buf = buf[i + 14 + n:]
                payload = body[8:]
                if flags & 1:
                    slot = self._pending.pop(seq, None)
                    if slot:
                        slot[1], slot[2] = flags, payload
                        slot[0].set()
                else:
                    try:
                        self.on_async(op, payload)
                    except Exception as e:  # never let a handler kill the reader
                        print(f"psxpipe: async handler error: {e!r}")
        self.alive = False
