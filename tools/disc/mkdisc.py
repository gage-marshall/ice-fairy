#!/usr/bin/env python3
"""
Build a bootable PlayStation disc image (BIN/CUE, one Mode 2/2352 track).

What the SCPH-5501 BIOS needs (scph5501 src/rom/main.c, rom/cdfs.c, shell/disccheck.c):
  - sector 4: license text. Lax shells (US/EU fats v2.x-v4.1, US PS one) ignore it; strict
    ones compare its first line with Sony's (see --license-text).
  - sectors 5-11: the boot logo, a TMD (tools/disc/gltf2tmd.py). Lax shells render it; strict
    ones compare it byte for byte with Sony's model.
  - ISO 9660: PVD at 16, a path table in one sector (<= 45 dirs), each directory read from its
    first sector only (<= 40 entries). This tool writes everything in the root.
  - SYSTEM.CNF (optional: without it the BIOS boots cdrom:PSX.EXE;1) and the PS-X EXE.
  - The CD controller's own SCEx check is outside this tool (the lead-in is not in a BIN).

Sectors are Mode 2 Form 1 with real EDC/ECC, so the image burns as-is.

Usage: mkdisc.py out.bin --exe main.exe [--tmd logo.tmd] [--license-text file] [--file NAME=path ...]
"""
import argparse, os, struct, time

SECTOR = 2352

# ------------------------------------------------------------------------- EDC / ECC (ECMA-130)
ECC_F = [0] * 256
ECC_B = [0] * 256
EDC = [0] * 256
for i in range(256):
    j = ((i << 1) ^ (0x11D if i & 0x80 else 0)) & 0xFF
    ECC_F[i] = j
    ECC_B[i ^ j] = i
    e = i
    for _ in range(8):
        e = (e >> 1) ^ (0xD8018001 if e & 1 else 0)
    EDC[i] = e


def edc(data):
    e = 0
    for b in data:
        e = (e >> 8) ^ EDC[(e ^ b) & 0xFF]
    return e


def ecc_block(src, major_count, minor_count, major_mult, minor_inc):
    size = major_count * minor_count
    out = bytearray(major_count * 2)
    for major in range(major_count):
        index = (major >> 1) * major_mult + (major & 1)
        a = b = 0
        for _ in range(minor_count):
            t = src[index]
            index += minor_inc
            if index >= size:
                index -= size
            a ^= t
            b ^= t
            a = ECC_F[a]
        a = ECC_B[ECC_F[a] ^ b]
        out[major] = a
        out[major + major_count] = a ^ b
    return out


def bcd(n):
    return (n // 10) << 4 | (n % 10)


def raw_sector(lba, data, submode, sub=None):
    """Mode 2 Form 1: sync, header, subheader x2, 2048 bytes, EDC, ECC (P then Q).
    With sub (4 bytes: file, channel, submode, coding) and submode bit 5 set: Form 2, 2324
    bytes of data and an EDC (XA audio)."""
    s = bytearray(SECTOR)
    s[0:12] = b"\x00" + b"\xFF" * 10 + b"\x00"
    m = lba + 150
    s[12:16] = bytes([bcd(m // 4500), bcd(m // 75 % 60), bcd(m % 75), 2])
    sub = bytes(sub) if sub else bytes([0, 0, submode, 0])
    s[16:24] = sub + sub
    if sub[2] & 0x20:
        s[24:2348] = data[:2324].ljust(2324, b"\0")
        s[2348:2352] = struct.pack("<I", edc(s[16:2348]))
        return bytes(s)
    assert len(data) == 2048
    s[24:2072] = data
    s[2072:2076] = struct.pack("<I", edc(s[16:2072]))
    hdr = bytes(s[12:16])
    s[12:16] = b"\0\0\0\0"                      # Mode 2: ECC is computed with a zero header
    s[2076:2248] = ecc_block(s[12:], 86, 24, 2, 86)
    s[2248:2352] = ecc_block(s[12:], 52, 43, 86, 88)
    s[12:16] = hdr
    return bytes(s)


# ----------------------------------------------------------------------------------- ISO 9660
def both16(v):
    return struct.pack("<H", v) + struct.pack(">H", v)


def both32(v):
    return struct.pack("<I", v) + struct.pack(">I", v)


def dir_date(t):
    return bytes([t.tm_year - 1900, t.tm_mon, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec, 0])


def dir_record(name, lba, size, is_dir, t):
    rec = bytearray([0, 0]) + both32(lba) + both32(size) + dir_date(t)
    rec += bytes([2 if is_dir else 0, 0, 0]) + both16(1) + bytes([len(name)]) + name
    if len(rec) % 2:
        rec += b"\0"
    rec[0] = len(rec)
    return bytes(rec)


def pad(s, n):
    return s.encode("ascii").ljust(n, b" ")[:n]


def pvd(volume_id, total, root_lba, pt_size, pt_l, pt_m, t):
    d = bytearray(2048)
    d[0] = 1
    d[1:6] = b"CD001"
    d[6] = 1
    d[8:40] = pad("PLAYSTATION", 32)
    d[40:72] = pad(volume_id, 32)
    d[80:88] = both32(total)
    d[120:124] = both16(1)
    d[124:128] = both16(1)
    d[128:132] = both16(2048)
    d[132:140] = both32(pt_size)
    d[140:144] = struct.pack("<I", pt_l)
    d[148:152] = struct.pack(">I", pt_m)
    d[156:190] = dir_record(b"\0", root_lba, 2048, True, t)
    d[190:318] = pad(volume_id, 128)            # volume set
    d[318:446] = pad("", 128)                   # publisher
    d[446:574] = pad("", 128)                   # preparer
    d[574:702] = pad("PLAYSTATION", 128)        # application
    for off in (702, 739, 776):
        d[off:off + 37] = pad("", 37)
    stamp = time.strftime("%Y%m%d%H%M%S00", t).encode() + b"\0"
    d[813:830] = stamp
    d[830:847] = stamp
    d[847:864] = b"0" * 16 + b"\0"
    d[864:881] = b"0" * 16 + b"\0"
    d[881] = 1
    d[1024:1032] = b"CD-XA001"                  # XA signature, as on retail discs
    return bytes(d)


def terminator():
    d = bytearray(2048)
    d[0] = 255
    d[1:6] = b"CD001"
    d[6] = 1
    return bytes(d)


def path_table(root_lba, big):
    return bytes([1, 0]) + struct.pack(">I" if big else "<I", root_lba) + struct.pack(">H" if big else "<H", 1) + b"\0\0"


# --------------------------------------------------------------------------------------- main
REPO = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
DEFAULT_LOGO = os.path.join(REPO, "assets", "logo", "cirno.tmd")
DEFAULT_LOGO_CREDITS = os.path.join(REPO, "assets", "credits", "cirno.txt")

DEFAULT_LICENSE = (
    "          Licensed  by          Sony Computer Entertainment Inc.\n"
    " is a phrase you will not find in the MIT license that follows:\n\n"
)


MIT = """MIT License

Copyright (c) 2026 gage-marshall

Permission is hereby granted, free of charge, to any person obtaining a copy of this software and
associated documentation files (the "Software"), to deal in the Software without restriction,
including without limitation the rights to use, copy, modify, merge, publish, distribute,
sublicense, and/or sell copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in all copies or
substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT
NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES
OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN
CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
"""


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("out", help="output .bin (a .cue is written next to it)")
    ap.add_argument("--exe", required=True, help="the PS-X EXE to boot")
    ap.add_argument("--exe-name", default="MAIN.EXE")
    ap.add_argument("--tmd", default=DEFAULT_LOGO,
                    help="boot logo for sectors 5-11 (<= 14336 bytes); default: the isometric Cirno "
                         "(its credits are added automatically); 'none' leaves the sectors empty")
    ap.add_argument("--license-text", help="file for sector 4 (default: the MIT joke + LICENSE)")
    ap.add_argument("--credits", action="append", default=[],
                    help="third-party credits file(s), appended to sector 4 after the license")
    ap.add_argument("--volume", default="PSX_PIO")
    ap.add_argument("--stack", default="801FFF00")
    ap.add_argument("--file", action="append", default=[], help="extra root file NAME=path")
    ap.add_argument("--xafile", action="append", default=[],
                    help="interleaved XA file NAME=path: 2336-byte records (subheader x2, 2328 bytes), "
                         "e.g. from mkstr.py; Form 2 records keep 2324 bytes, Form 1 records 2048")
    ap.add_argument("--pad-to", type=int, default=0, metavar="SECTORS",
                    help="add DUMMY.BIN, placed last on the disc, so the image has at least this many sectors "
                         "(as retail discs pad). Untested as a fix: on a SCPH-5501 both 50-minute padded CD-Rs, "
                         "one sector repeated, failed at spin-up, while the same disc unpadded read fine")
    args = ap.parse_args()
    t = time.gmtime()

    # system area
    system = [bytes(2048)] * 16
    if args.license_text:
        lic = open(args.license_text, "rb").read()
    else:
        root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
        mit = os.path.join(root, "LICENSE")
        # only the MIT text: the LICENSE's "Not covered" section after the --- points at repo paths
        # (hw/, assets/credits/), and the credits that matter on the disc follow in full anyway
        text = open(mit, "rb").read().split(b"\n---\n")[0].rstrip() + b"\n" if os.path.exists(mit) else MIT.encode()
        lic = DEFAULT_LICENSE.encode() + text
    credits = list(args.credits)
    if args.tmd == DEFAULT_LOGO and DEFAULT_LOGO_CREDITS not in credits:
        credits.insert(0, DEFAULT_LOGO_CREDITS)   # CC BY-NC: the attribution travels with it (and
                                                  # its file opens with the "Third-party credits" heading)
    if args.tmd == "none":
        args.tmd = None
    for c in credits:
        lic += b"\n" + open(c, "rb").read()
    assert len(lic) <= 2048, f"sector 4 holds 2048 bytes, the license and credits are {len(lic)}"
    system[4] = lic.ljust(2048, b"\0")
    if args.tmd:
        tmd = open(args.tmd, "rb").read()
        assert len(tmd) <= 7 * 2048, "TMD over the shell's 7 sectors"
        tmd = tmd.ljust(7 * 2048, b"\0")
        for k in range(7):
            system[5 + k] = tmd[k * 2048:(k + 1) * 2048]

    # files: SYSTEM.CNF, the EXE, extras; all in the root, sorted as ISO 9660 wants
    exe = open(args.exe, "rb").read()
    assert exe[:8] == b"PS-X EXE", "not a PS-X EXE"
    cnf = f"BOOT = cdrom:\\{args.exe_name};1\r\nTCB = 4\r\nEVENT = 10\r\nSTACK = {args.stack}\r\n".encode()
    files = {args.exe_name: exe, "SYSTEM.CNF": cnf}
    for spec in args.file:
        name, path = spec.split("=", 1)
        files[name.upper()] = open(path, "rb").read()
    xa = {}
    for spec in args.xafile:
        name, path = spec.split("=", 1)
        raw = open(path, "rb").read()
        assert len(raw) % 2336 == 0, f"{path}: not 2336-byte records"
        xa[name.upper()] = [raw[k:k + 2336] for k in range(0, len(raw), 2336)]
        files[name.upper()] = b""
    names = sorted(files)
    assert len(names) + 2 <= 40, "the BIOS reads at most 40 root entries"

    PT_L, PT_M, ROOT = 18, 19, 20
    lba = ROOT + 1
    layout = {}
    def nsect(n):
        return len(xa[n]) if n in xa else max(1, (len(files[n]) + 2047) // 2048)

    PAD = "DUMMY.BIN"
    if args.pad_to:
        assert PAD not in files, f"--pad-to adds its own {PAD}"
        names = sorted(names + [PAD])
        files[PAD] = b""
    # Where files sit on the disc (the directory stays sorted): SYSTEM.CNF and the EXE first, right after
    # the root, as retail discs have them (sectors 23/24 on SotN and Spyro 2), so booting needs only short
    # seeks at the hub; then plain files, then streams, then the padding. Sony's developer guide says to
    # avoid seeking in a disc's last three minutes: with MAIN.EXE behind a 67 MB stream, in the last minute
    # of a 7-minute CD-R, a SCPH-5501 failed every seek to it.
    first = ["SYSTEM.CNF", args.exe_name]
    order = first + [n for n in names if n not in first and n not in xa and n != PAD] \
        + [n for n in names if n in xa] + ([PAD] if args.pad_to else [])
    for n in order:
        layout[n] = lba
        if n != PAD:
            lba += nsect(n)
    if args.pad_to:
        pad = max(1, args.pad_to - 150 - lba)
        files[PAD] = (b"DUMMY: pads the disc out, as retail discs do; a short CD-R does not read in a PlayStation drive.\n"
                      * 21).ljust(2048, b" ") * pad
        lba += pad
    total = lba

    root = dir_record(b"\0", ROOT, 2048, True, t) + dir_record(b"\1", ROOT, 2048, True, t)
    for n in names:
        root += dir_record(f"{n};1".encode(), layout[n], nsect(n) * 2048 if n in xa else len(files[n]), False, t)
    assert len(root) <= 2048
    sectors = system + [pvd(args.volume, total, ROOT, 10, PT_L, PT_M, t), terminator(),
                        path_table(ROOT, False).ljust(2048, b"\0"), path_table(ROOT, True).ljust(2048, b"\0"),
                        root.ljust(2048, b"\0")]
    submodes = [0x08] * 16 + [0x09, 0x89, 0x89, 0x89, 0x89]
    subs = {}
    for n in order:
        if n in xa:
            for rec in xa[n]:
                subs[len(sectors)] = rec[:4]
                sectors.append(rec[8:])
                submodes.append(rec[2])
            continue
        data = files[n]
        count = max(1, (len(data) + 2047) // 2048)
        for k in range(count):
            sectors.append(data[k * 2048:(k + 1) * 2048].ljust(2048, b"\0"))
            submodes.append(0x89 if k == count - 1 else 0x08)
    # 150 sectors of postgap, as mastering tools write before the lead-out
    sectors += [bytes(2048)] * 150
    submodes += [0x00] * 150
    with open(args.out, "wb") as f:
        for i, (d, sm) in enumerate(zip(sectors, submodes)):
            sub = subs.get(i)
            f.write(raw_sector(i, d if (sub and sub[2] & 0x20) else d[:2048], sm, sub))
    cue = os.path.splitext(args.out)[0] + ".cue"
    with open(cue, "w") as f:
        f.write(f'FILE "{os.path.basename(args.out)}" BINARY\n  TRACK 01 MODE2/2352\n    INDEX 01 00:00:00\n')
    print(f"{args.out}: {len(sectors)} sectors, files {', '.join(f'{n}@{layout[n]}' for n in order)}")
    print(f"{cue}")


if __name__ == "__main__":
    main()
