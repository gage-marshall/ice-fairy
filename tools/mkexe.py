#!/usr/bin/env python3
"""Linked newscc ECOFF -> PS-X EXE.

    tools/mkexe.py <image.out> <out.exe> [--stack 0x801FFF00]

The text segment is every loaded section from the lowest address up, padded to 2 KB. bss goes in the
header (b_addr/b_size) for the loader to zero.
"""
import argparse, os, struct, sys
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ecoff

REGION = b"Sony Computer Entertainment Inc. for North America area"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("image"); ap.add_argument("out")
    ap.add_argument("--stack", type=lambda x: int(x, 0), default=0x801FFF00)
    a = ap.parse_args()
    entry, secs = ecoff.parse(a.image)
    loaded = [(v, d) for n, v, sz, d in secs if d is not None and sz]
    bss = [(v, sz) for n, v, sz, d in secs if d is None and sz]
    base = min(v for v, _ in loaded)
    text = bytearray(max(v + len(d) for v, d in loaded) - base)
    for v, d in loaded:
        text[v - base:v - base + len(d)] = d
    text += b"\0" * (-len(text) % 2048)
    b_addr = min((v for v, _ in bss), default=0)
    b_size = (max((v + sz for v, sz in bss), default=0) - b_addr) if bss else 0
    hdr = bytearray(2048)
    hdr[0:8] = b"PS-X EXE"
    struct.pack_into("<IIIIIIIIII", hdr, 0x10, entry, 0, base, len(text), 0, 0, b_addr, b_size, a.stack, 0)
    hdr[0x4C:0x4C + len(REGION)] = REGION
    open(a.out, "wb").write(bytes(hdr) + bytes(text))
    print(f"{a.out}: pc {entry:#010x}, text {base:#010x} +{len(text):#x}, bss {b_addr:#010x} +{b_size:#x}")


if __name__ == "__main__":
    main()
