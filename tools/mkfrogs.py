#!/usr/bin/env python3
"""Assets for Freeze the Frogs -> a C header (psx/build.sh: build/psx/gen/frogs_data.h).

  - sound effects, synthesized here and encoded as SPU ADPCM (16-byte blocks of 28 samples, the
    same predictor filters as XA): sfx_data (all of them, each padded to 64 bytes for DMA), sfx_off,
    sfx_len (bytes), SFX_RATE_PITCH (the voice pitch for their 22050 Hz)
  - the memory card save's icon (16x16, 4bpp, with its 16-colour CLUT) and its Shift-JIS title

usage: mkfrogs.py out.h [--wav dir]   (--wav also writes each effect as a .wav to listen to)
"""
import math, random, struct, sys, os

RATE = 22050
random.seed(9)

# ------------------------------------------------------------------------------------- synthesis

def env(t, a, d):                       # attack then exponential decay
    return min(1.0, t / a) * math.exp(-t / d) if a > 0 else math.exp(-t / d)


def sfx_shot():                          # a bright zap sweeping down
    n = int(0.16 * RATE); out = []; ph = 0.0
    for i in range(n):
        t = i / RATE
        f = 2600 * math.exp(-t * 14) + 700
        ph += 2 * math.pi * f / RATE
        s = 0.6 * math.sin(ph) + 0.25 * math.sin(3 * ph) * math.exp(-t * 30)
        s += 0.15 * (random.random() * 2 - 1) * math.exp(-t * 40)
        out.append(s * env(t, 0.003, 0.06))
    return out


def sfx_freeze():                        # a crystal chime: inharmonic partials, shimmering
    n = int(0.45 * RATE); out = []
    parts = [(1046.5, 1.0, 0.18), (1568.0, 0.6, 0.14), (2093.0, 0.5, 0.10), (2793.8, 0.35, 0.07),
             (3520.0, 0.25, 0.05), (4186.0, 0.2, 0.035)]
    for i in range(n):
        t = i / RATE
        s = sum(a * math.sin(2 * math.pi * f * t + 0.3 * math.sin(2 * math.pi * 7 * t)) * math.exp(-t / d)
                for f, a, d in parts)
        out.append(0.42 * s * min(1.0, t / 0.002))
    return out


def sfx_shatter():                       # a burst of noise, then tinkling shards
    n = int(0.5 * RATE); out = []; lp = 0.0
    tinks = [(random.uniform(0.02, 0.35), random.uniform(2500, 5200)) for _ in range(14)]
    for i in range(n):
        t = i / RATE
        nz = random.random() * 2 - 1
        lp += (nz - lp) * 0.55
        s = (nz - lp) * 0.9 * math.exp(-t / 0.05)
        for t0, f in tinks:
            if t > t0:
                s += 0.22 * math.sin(2 * math.pi * f * (t - t0)) * math.exp(-(t - t0) / 0.03)
        out.append(0.55 * s)
    return out


def sfx_croak():                         # "rib-bit": two buzzy low pulses
    n = int(0.34 * RATE); out = []; ph = 0.0
    for i in range(n):
        t = i / RATE
        on = (t < 0.12) or (0.17 < t < 0.30)
        f = 150 + 60 * math.sin(2 * math.pi * 26 * t) + (40 if t > 0.17 else 0)
        ph += 2 * math.pi * f / RATE
        saw = (ph / math.pi) % 2 - 1
        s = (0.7 * saw + 0.3 * math.sin(2 * ph)) * (0.5 + 0.5 * math.sin(2 * math.pi * 32 * t))
        g = 1.0 if on else 0.0
        out.append(0.55 * s * g)
    return smooth(out, 0.35)


def sfx_splash():                        # a frog makes it ashore: a falling plop and spray
    n = int(0.5 * RATE); out = []; ph = 0.0; lp = 0.0
    for i in range(n):
        t = i / RATE
        f = 500 * math.exp(-t * 9) + 90
        ph += 2 * math.pi * f / RATE
        nz = random.random() * 2 - 1
        lp += (nz - lp) * 0.25
        s = 0.6 * math.sin(ph) * math.exp(-t / 0.12) + 0.6 * lp * math.exp(-t / 0.2)
        out.append(0.8 * s)
    return out


def tone(f, dur, shape=0.5, decay=0.25):
    n = int(dur * RATE); out = []
    for i in range(n):
        t = i / RATE
        p = (f * t) % 1.0
        sq = 1.0 if p < shape else -1.0
        out.append((0.45 * sq + 0.55 * math.sin(2 * math.pi * f * t)) * math.exp(-t / decay) * min(1.0, t / 0.004))
    return out


def sfx_levelup():                       # a bright arpeggio up
    out = []
    for k, f in enumerate([523.25, 659.25, 783.99, 1046.5, 1318.5]):
        out += [0.45 * s for s in tone(f, 0.075 if k < 4 else 0.3, 0.25, 0.08 if k < 4 else 0.15)]
    return out


def sfx_perfect():                       # Perfect Freeze: a rising whoosh, then a big chime
    n = int(0.45 * RATE); out = []; ph = 0.0; lp = 0.0
    for i in range(n):
        t = i / RATE
        f = 300 + 3000 * (t / 0.45) ** 2
        ph += 2 * math.pi * f / RATE
        nz = random.random() * 2 - 1
        lp += (nz - lp) * (0.05 + 0.6 * t / 0.45)
        out.append((0.35 * math.sin(ph) + 0.5 * lp) * (t / 0.45))
    return out + [1.2 * s for s in sfx_freeze()]


def sfx_gameover():                      # a slow minor arpeggio down
    out = []
    for f in [659.25, 587.33, 523.25, 440.0, 329.63]:
        out += [0.4 * s for s in tone(f, 0.17, 0.5, 0.2)]
    return out + [0.4 * s for s in tone(220.0, 0.5, 0.5, 0.3)]


def smooth(x, a):
    y, o = 0.0, []
    for s in x:
        y += (s - y) * a
        o.append(y)
    return o


SFX = [("SHOT", sfx_shot), ("FREEZE", sfx_freeze), ("SHATTER", sfx_shatter), ("CROAK", sfx_croak),
       ("SPLASH", sfx_splash), ("LEVELUP", sfx_levelup), ("PERFECT", sfx_perfect), ("GAMEOVER", sfx_gameover)]

# ------------------------------------------------------------------------------------ SPU ADPCM

F0 = [0, 60, 115, 98, 122]
F1 = [0, 0, -52, -55, -60]


def encode_block(x, s1, s2):
    """28 samples -> (16 bytes, new s1, s2, squared error): the best filter and shift."""
    best = None
    for f in range(5):
        # the shift that fits this filter's residuals (predicted from the input, a fair estimate)
        p1, p2, peak = s1, s2, 0
        for v in x:
            r = v - ((p1 * F0[f] + p2 * F1[f] + 32) >> 6)
            peak = max(peak, abs(r))
            p2, p1 = p1, v
        shift = 12
        while shift > 0 and peak > (7 << (12 - shift)):
            shift -= 1
        for sh in (shift, max(0, shift - 1)):
            p1, p2, err, nib = s1, s2, 0, []
            for v in x:
                pred = (p1 * F0[f] + p2 * F1[f] + 32) >> 6
                q = (v - pred + (1 << (11 - sh)) if sh < 12 else v - pred) >> (12 - sh)
                q = max(-8, min(7, q))
                out = max(-32768, min(32767, (q << (12 - sh)) + pred))
                err += (v - out) ** 2
                nib.append(q & 15)
                p2, p1 = p1, out
            if best is None or err < best[0]:
                best = (err, f, sh, nib, p1, p2)
    err, f, sh, nib, p1, p2 = best
    data = bytes([sh | f << 4, 0]) + bytes(nib[i] | nib[i + 1] << 4 for i in range(0, 28, 2))
    return data, p1, p2, err


def adpcm(samples):
    pcm = [max(-32768, min(32767, int(s * 32767))) for s in samples]
    pcm += [0] * (-len(pcm) % 28)
    out, s1, s2 = bytearray(), 0, 0
    for i in range(0, len(pcm), 28):
        b, s1, s2, _ = encode_block(pcm[i:i + 28], s1, s2)
        out += b
    out += bytes(16)                    # a silent block to end on
    out[-15] = 0x01                     # end flag: the voice releases (instantly: see spu.c)
    out += bytes(-len(out) % 64)        # whole DMA blocks
    return bytes(out)

# ------------------------------------------------------------------------------- the save icon

ICON = """
................
....ww....ww....
...wkkw..wkkw...
...wkkwggwkkw...
..ggwwggggwwgg..
.gggggggggggggg.
.ggggggggggggggg
gggrrrrrrrrrrggg
ggggrrrrrrrrgggg
.gggggggggggggg.
..cccccccccccc..
.cwcccwcccccwcc.
.ccccccccwccccc.
..cccwccccccwc..
...cccccccccc...
................
"""
PAL = {".": (0, 0, 0, 0), "w": (31, 31, 31, 1), "k": (2, 2, 4, 1), "g": (8, 26, 10, 1), "r": (24, 6, 8, 1),
       "c": (14, 26, 31, 1)}


def icon():
    rows = [r for r in ICON.strip("\n").split("\n")]
    keys = list(PAL)
    clut = b"".join(struct.pack("<H", 0 if k == "." else (PAL[k][0] | PAL[k][1] << 5 | PAL[k][2] << 10 | 0x8000))
                    for k in keys) + bytes(2 * (16 - len(keys)))
    pix = bytearray()
    for r in rows:
        for x in range(0, 16, 2):
            pix.append(keys.index(r[x]) | keys.index(r[x + 1]) << 4)
    return clut, bytes(pix)


def sjis(s):                            # ASCII -> full-width Shift-JIS, as the BIOS shows titles
    out = bytearray()
    for c in s:
        if c == " ":
            out += b"\x81\x40"
        elif "0" <= c <= "9":
            out += struct.pack(">H", 0x824F + ord(c) - ord("0"))
        elif "A" <= c <= "Z":
            out += struct.pack(">H", 0x8260 + ord(c) - ord("A"))
        elif "a" <= c <= "z":
            out += struct.pack(">H", 0x8281 + ord(c) - ord("a"))
        elif c == "!":
            out += b"\x81\x49"
        elif c == "-":
            out += b"\x81\x7C"
        else:
            raise ValueError(c)
    return bytes(out)

# ------------------------------------------------------------------------------------ output

def carray(name, data, ctype="u8"):
    lines = [f"static {ctype} {name}[{len(data)}] = {{"]
    for i in range(0, len(data), 16):
        lines.append("    " + ", ".join(f"0x{b:02X}" for b in data[i:i + 16]) + ",")
    lines.append("};")
    return "\n".join(lines)


def main():
    out = sys.argv[1]
    wav = sys.argv[sys.argv.index("--wav") + 1] if "--wav" in sys.argv else None
    blob, offs, lens = bytearray(), [], []
    for name, fn in SFX:
        s = fn()
        peak = max(abs(v) for v in s) or 1
        s = [v * 0.9 / peak for v in s]
        if wav:
            os.makedirs(wav, exist_ok=True)
            import wave
            with wave.open(os.path.join(wav, name.lower() + ".wav"), "wb") as w:
                w.setnchannels(1); w.setsampwidth(2); w.setframerate(RATE)
                w.writeframes(b"".join(struct.pack("<h", int(v * 32767)) for v in s))
        a = adpcm(s)
        offs.append(len(blob)); lens.append(len(a))
        blob += a
    clut, pix = icon()
    title = sjis("Cirno - Freeze the Frogs!")
    words = struct.unpack(f"<{len(blob) // 4}I", blob)
    with open(out, "w") as f:
        f.write("/* Generated by tools/mkfrogs.py: do not edit. */\n")
        for i, (name, _) in enumerate(SFX):
            f.write(f"#define SFX_{name} {i}\n")
        f.write(f"#define N_SFX {len(SFX)}\n#define SFX_BYTES {len(blob)}\n")
        f.write(f"#define SFX_RATE_PITCH 0x{round(RATE * 4096 / 44100):04X}\n")
        f.write(f"static u32 sfx_off[N_SFX] = {{ {', '.join(str(o) for o in offs)} }};\n")
        f.write(f"static u32 sfx_len[N_SFX] = {{ {', '.join(str(n) for n in lens)} }};\n")
        f.write(f"static u32 sfx_data[{len(words)}] = {{\n")
        for i in range(0, len(words), 8):
            f.write("    " + ", ".join(f"0x{w:08X}" for w in words[i:i + 8]) + ",\n")
        f.write("};\n")
        f.write(carray("icon_clut", clut) + "\n")
        f.write(carray("icon_pix", pix) + "\n")
        f.write(carray("save_title", title + b"\0\0") + "\n")
    print(f"{out}: {len(SFX)} effects, {len(blob)} bytes of ADPCM, icon, title")


if __name__ == "__main__":
    main()
