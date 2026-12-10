#!/usr/bin/env python3
"""MIPS ECOFF (newscc ld2.11 output) -> flat binary, plus the facts the loaders need.

    tools/ecoff.py bin <image.out> <out.bin> --base 0xBF000000 [--max 0x800]
    tools/ecoff.py info <image.out>

Loaded sections are laid out at (vaddr - base); gaps are zero. bss is not emitted, but its end is
reported (and checked against --limit) so a payload knows how much RAM it really occupies.
Section layout logic follows scph5501's tools/ecoff2bin.py.
"""
import argparse, struct, sys

NOLOAD = (".bss", ".sbss")


def parse(path):
    d = open(path, "rb").read()
    e = ">" if struct.unpack_from(">H", d)[0] in (0x160, 0x162) else "<"
    _, nscns, _, _, _, opthdr, _ = struct.unpack_from(e + "HHIIIHH", d, 0)
    entry, = struct.unpack_from(e + "I", d, 20 + 16)          # a.out header: magic vstamp tsize dsize bsize entry
    secs = []
    for i in range(nscns):
        name, _, vaddr, size, scnptr = struct.unpack_from(e + "8sIIII", d, 20 + opthdr + 40 * i)
        name = name.split(b"\0")[0].decode()
        secs.append((name, vaddr, size, d[scnptr:scnptr + size] if scnptr and name not in NOLOAD else None))
    return entry, secs


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("cmd", choices=["bin", "info"])
    ap.add_argument("image")
    ap.add_argument("out", nargs="?")
    ap.add_argument("--base", type=lambda x: int(x, 0))
    ap.add_argument("--max", type=lambda x: int(x, 0), help="largest allowed binary size")
    ap.add_argument("--limit", type=lambda x: int(x, 0), help="address nothing (bss included) may reach")
    a = ap.parse_args()
    entry, secs = parse(a.image)
    end = max((v + s for _, v, s, _ in secs if s), default=0)
    if a.cmd == "info":
        print(f"entry {entry:#010x}  end {end:#010x}")
        for name, v, s, data in secs:
            if s:
                print(f"  {name:8s} {v:#010x} +{s:#x}{'' if data is not None else ' (noload)'}")
        return
    if a.limit is not None and end > a.limit:
        sys.exit(f"{a.image}: image ends at {end:#x}, past the limit {a.limit:#x}")
    loaded = [(n, v, d) for n, v, s, d in secs if d is not None and s]
    size = max(v + len(d) for _, v, d in loaded) - a.base
    size = (size + 3) & ~3
    if a.max is not None and size > a.max:
        sys.exit(f"{a.image}: {size:#x} bytes, more than the {a.max:#x} allowed")
    img = bytearray(size)
    for name, v, d in loaded:
        off = v - a.base
        if off < 0:
            sys.exit(f"{a.image}: {name} at {v:#x} is below the base {a.base:#x}")
        if any(img[off:off + len(d)]):
            sys.exit(f"{a.image}: {name} overlaps another section")
        img[off:off + len(d)] = d
    open(a.out, "wb").write(img)
    print(f"{a.out}: {size} bytes, entry {entry:#010x}, image end {end:#010x}")


if __name__ == "__main__":
    main()
