#!/usr/bin/env python3
"""
Build a streaming video for psx/menu's player: an interleaved XA file (.str) and its index (.idx).

    mkstr.py video.mp4 out_prefix [--levels 8] [--keyframe 90]

Stream layout: 2x speed (150 sectors/s), period 8: sectors 0..6 are video data (Mode 2
Form 1), sector 7 is XA ADPCM audio (Form 2, 37.8 kHz stereo; the CD controller plays it
through the SPU by itself). The CD's read position is therefore the audio clock: the player
counts data sectors and shows frame f when the stream reaches T(f) = PREROLL + LATENCY + 5f.

Video: 320x240, `levels` grey levels (a 4bpp texture with a grey CLUT), raster order.
Each frame is a run list against the previous frame; keyframes (no skips) every `keyframe`
frames, so a lost sector heals. Run byte: high nibble 0 = skip (keep the previous pixels),
1..15 = grey level + 1; low nibble 0..14 = length 1..15, 15 = extended: the next byte
0..254 = length 16..270, 255 = the next u16 is the length.

Every data sector starts with its own index (u32 0xBA000000 | data index), so the player puts
each sector in the right ring slot and keeps time even when the drive drops one; a frame missing
a sector is skipped and the picture holds until the next keyframe.

Placement: each frame starts at a data-sector boundary, as late as possible before its
deadline (the player keeps a ring of RING sectors, so data must not arrive too early),
working backward from the end; PREROLL grows until the first frame fits.

.str: 2336-byte records (8-byte subheader + 2328 bytes), placed by mkdisc.py --xafile.
.idx: 'BAPL', u16 frames, u16 preroll, u16 latency, u16 ring, u16 levels, u16 0, then per
frame u16 first data sector, u16 bytes (bit 15: keyframe).
"""
import argparse, os, struct, subprocess, sys
import numpy as np

W, H = 320, 240
PERIOD, AUDIO_SLOT = 8, 7
SECTORS_PER_FRAME = 5          # 150 sectors/s / 30 fps
LATENCY = 12                   # sectors between an XA sector arriving and its sound: tune by ear
RING = 128                     # the player's ring of data sectors
PAYLOAD = 2044                 # each data sector: u32 (0xBA000000 | data index), then frame bytes
SECTOR_MAGIC = 0xBA000000
DATA_SUB = bytes([1, 0, 0x48, 0])          # file 1, channel 0, realtime | data (as retail STR video)
AUDIO_SUB = bytes([1, 0, 0x64, 0x01])      # realtime | form 2 | audio; stereo 37.8 kHz 4-bit


def frames(path, levels):
    p = subprocess.Popen(["ffmpeg", "-nostdin", "-v", "error", "-i", path, "-vf", f"scale={W}:{H}:flags=area",
                          "-f", "rawvideo", "-pix_fmt", "gray", "-"], stdout=subprocess.PIPE)
    while True:
        b = p.stdout.read(W * H)
        if len(b) < W * H:
            return
        yield np.frombuffer(b, np.uint8)


def runs_bytes(sym):
    """sym: int array, -1 = skip, else level. Returns the run-coded bytes."""
    ch = np.flatnonzero(np.diff(sym)) + 1
    starts = np.concatenate([[0], ch])
    lens = np.diff(np.concatenate([starts, [len(sym)]]))
    out = bytearray()
    for st, n in zip(starts.tolist(), lens.tolist()):
        code = (sym[st] + 1) << 4
        while n > 65535:
            out += bytes([code | 15, 255]) + struct.pack("<H", 65535)
            n -= 65535
        if n <= 15:
            out.append(code | (n - 1))
        elif n <= 270:
            out += bytes([code | 15, n - 16])
        else:
            out += bytes([code | 15, 255]) + struct.pack("<H", n)
    return bytes(out)


def encode_video(path, levels, keyframe):
    step = 256 / levels
    prev = None
    out = []
    for f, img in enumerate(frames(path, levels)):
        v = img.astype(np.float32)
        q = np.minimum((v / step).astype(np.int16), levels - 1)
        if prev is not None:
            # hysteresis: keep the old level unless the pixel moved well into another band
            centre = (prev.astype(np.float32) + 0.5) * step
            q = np.where(np.abs(v - centre) < step * 0.8, prev, q)
        key = prev is None or f % keyframe == 0
        sym = q.copy() if key else np.where(q == prev, -1, q)
        prev = q
        out.append(runs_bytes(sym))
    return out


def data_index_to_stream(d):
    return d + d // (PERIOD - 1)


def layout(sizes, preroll):
    """As-late-as-possible frame placement. Returns (starts, total data sectors) or None."""
    n = len(sizes)
    nsec = [max(1, (s + PAYLOAD - 1) // PAYLOAD) for s in sizes]
    starts = [0] * n
    limit = 1 << 30
    for f in range(n - 1, -1, -1):
        t = preroll + LATENCY + SECTORS_PER_FRAME * f - 2      # read completely by here
        # last data index whose stream sector is < t
        d = (t * (PERIOD - 1)) // PERIOD
        while data_index_to_stream(d) >= t:
            d -= 1
        end = min(d, limit - 1)
        starts[f] = end - nsec[f] + 1
        limit = starts[f]
        if end - starts[f] + 1 > RING - 16 or d - starts[f] > RING - 16:
            return None
    if starts[0] < 0:
        return None
    return starts, nsec


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("video")
    ap.add_argument("out")
    ap.add_argument("--levels", type=int, default=8)
    ap.add_argument("--keyframe", type=int, default=90)
    ap.add_argument("--xaenc", default=os.path.join(os.path.dirname(os.path.abspath(sys.argv[0])),
                                                    "..", "..", "build", "disc", "xaenc"))
    a = ap.parse_args()

    enc = encode_video(a.video, a.levels, a.keyframe)
    sizes = [len(e) for e in enc]
    print(f"video: {len(enc)} frames, avg {sum(sizes) / len(sizes):.0f} B, max {max(sizes)} B, "
          f"{sum(sizes) * 30 / len(sizes) / 1024:.0f} KB/s")

    # audio through files, not pipes (a 33 MB pipe into xaenc deadlocks communicate())
    raw, xaf, sil = a.out + ".pcm", a.out + ".xa", a.out + ".sil"
    subprocess.run(["ffmpeg", "-nostdin", "-v", "error", "-y", "-i", a.video, "-vn", "-ar", "37800", "-ac", "2",
                    "-f", "s16le", raw], check=True)
    with open(raw, "rb") as fi, open(xaf, "wb") as fo:
        subprocess.run([a.xaenc], stdin=fi, stdout=fo, check=True)
    with open(sil, "wb") as f:
        f.write(bytes(2016 * 4))
    with open(sil, "rb") as fi:
        silence = subprocess.run([a.xaenc], stdin=fi, capture_output=True, check=True).stdout
    xa = open(xaf, "rb").read()
    audio = [xa[k:k + 2304] for k in range(0, len(xa), 2304)]
    for t in (raw, sil):
        os.remove(t)

    preroll = 0
    while True:
        r = layout(sizes, preroll)
        if r:
            break
        preroll += PERIOD
        if preroll > 150 * 10:
            sys.exit("cannot place the video: too big for the stream")
    starts, nsec = r
    k0 = preroll // PERIOD                       # the first audio sector with the song
    total_stream = max(preroll + LATENCY + SECTORS_PER_FRAME * len(enc), (k0 + len(audio)) * PERIOD) + PERIOD
    total_stream += -total_stream % PERIOD
    data = {}
    for f, e in enumerate(enc):
        for k in range(nsec[f]):
            data[starts[f] + k] = e[k * PAYLOAD:(k + 1) * PAYLOAD].ljust(PAYLOAD, b"\0")
    recs = bytearray()
    d = 0
    for s in range(total_stream):
        if s % PERIOD == AUDIO_SLOT:
            k = s // PERIOD - k0
            payload = audio[k] if 0 <= k < len(audio) else silence
            sub = bytearray(AUDIO_SUB)
            if s + 1 == total_stream:
                sub[2] |= 0x80
            recs += bytes(sub) + bytes(sub) + payload.ljust(2328, b"\0")
        else:
            body = struct.pack("<I", SECTOR_MAGIC | d) + data.get(d, bytes(PAYLOAD))
            recs += DATA_SUB + DATA_SUB + body.ljust(2328, b"\0")
            d += 1
    with open(a.out + ".str", "wb") as f:
        f.write(recs)
    idx = struct.pack("<4s6H", b"BAPL", len(enc), preroll, LATENCY, RING, a.levels, 0)
    for f in range(len(enc)):
        key = 0x8000 if (f == 0 or f % a.keyframe == 0) else 0
        idx += struct.pack("<HH", starts[f], sizes[f] | key)
    with open(a.out + ".idx", "wb") as f:
        f.write(idx)
    lead = max(data_index_to_stream(starts[f]) for f in range(len(enc)))
    print(f"stream: {total_stream} sectors ({total_stream / 150:.1f} s, {len(recs) / 1e6:.1f} MB), "
          f"preroll {preroll}, {len(data)} of {d} data sectors used; idx {len(idx)} B")


if __name__ == "__main__":
    main()
