#!/usr/bin/env python3
"""Frostdelve's block textures -> a C header (the SDK build: build/psx/gen/frostdelve/assets.h).

Fourteen 16x16 tiles of pixel art, drawn procedurally here: each a 4bpp image with its own 16-colour palette.
They go to VRAM as one 256x16 4bpp strip (tile t at u = 16 t) and one row of 16 palettes.

usage: assets.py out.h [--png preview.png]
"""
import random, struct, sys

T = 16
random.seed(0xF057)

TILES = ["STONE", "DIRT", "SNOW", "SNOW_SIDE", "ICE", "COAL", "GOLD", "CRYSTAL", "BEDROCK", "BRICK",
         "BLUE_ICE", "LOG_SIDE", "LOG_TOP", "NEEDLES"]


def shades(c0, c1, n):
    """n colours from c0 to c1 (8-bit RGB)."""
    return [tuple(round(c0[k] + (c1[k] - c0[k]) * i / max(1, n - 1)) for k in range(3)) for i in range(n)]


def blank(v=0):
    return [[v] * T for _ in range(T)]


def speckle(img, lo, hi, blob=0.0):
    """Fill with values lo..hi, smoothed a little so it reads as rock, not static."""
    for y in range(T):
        for x in range(T):
            img[y][x] = random.randint(lo, hi)
    if blob:
        for _ in range(2):
            out = blank()
            for y in range(T):
                for x in range(T):
                    s = img[y][x] * 2 + img[(y + 1) % T][x] + img[y][(x + 1) % T] + img[y - 1][x] + img[y][x - 1]
                    out[y][x] = round(s / 6 * (1 - blob) + img[y][x] * blob)
            img = out
    return img


def clusters(img, val, n, size, avoid=None):
    for _ in range(n):
        cx, cy = random.randrange(T), random.randrange(T)
        for _ in range(size):
            x, y = (cx + random.randint(-1, 1)) % T, (cy + random.randint(-1, 1)) % T
            img[y][x] = val + random.randint(0, 1)
            cx, cy = x, y
    return img


def stone():
    pal = shades((58, 62, 72), (150, 156, 168), 8)
    img = speckle(blank(), 1, 7, 0.3)
    for _ in range(3):                                  # cracks
        x, y = random.randrange(T), random.randrange(T)
        for _ in range(6):
            img[y][x] = 0
            x, y = (x + random.choice((-1, 0, 1))) % T, (y + 1) % T
    return pal, img


def dirt():
    pal = shades((52, 34, 24), (128, 90, 60), 8)
    img = speckle(blank(), 1, 6, 0.2)
    for _ in range(10):
        img[random.randrange(T)][random.randrange(T)] = 7
    return pal, img


def snow():
    pal = shades((170, 190, 220), (250, 252, 255), 7) + [(140, 220, 255)]
    img = speckle(blank(), 2, 6, 0.1)
    for _ in range(6):
        img[random.randrange(T)][random.randrange(T)] = 7   # sparkles
    return pal, img


def snow_side():
    dpal, dimg = dirt()
    spal = shades((170, 190, 220), (250, 252, 255), 7) + [(140, 220, 255)]
    pal = dpal + spal                                   # 0-7 dirt, 8-15 snow
    img = [row[:] for row in dimg]
    edge = [random.choice((3, 4, 4, 5)) for _ in range(T)]
    for x in range(T):
        for y in range(edge[x]):
            img[y][x] = 8 + random.randint(3, 6)
        img[edge[x]][x] = 8                             # the snow's shadowed lip
    return pal, img


def ice():
    pal = shades((70, 120, 190), (200, 235, 255), 7) + [(255, 255, 255)]
    img = speckle(blank(), 2, 4, 0.6)
    for k in range(-T, T, 5):                           # diagonal streaks
        for i in range(T):
            x, y = i, i + k
            if 0 <= y < T:
                img[y][x] = 5 + (i % 3 == 0)
    for _ in range(4):
        img[random.randrange(T)][random.randrange(T)] = 7
    return pal, img


def ore(colours):
    pal, img = stone()
    pal = pal[:12] if len(pal) > 12 else pal + [(0, 0, 0)] * (12 - len(pal))
    pal = pal[:8] + [pal[7]] * 4
    pal = pal[:12] + colours                            # 12-15: the ore
    return pal, clusters(img, 12, 4, 5)


def crystal():
    pal = shades((30, 30, 44), (80, 84, 100), 8) + shades((40, 150, 220), (210, 250, 255), 5) + \
        [(200, 120, 255), (255, 200, 255), (255, 255, 255)]
    img = speckle(blank(), 0, 7, 0.4)
    for _ in range(4):                                  # shards: short bright diagonals
        x, y = random.randrange(2, T - 2), random.randrange(3, T)
        for i in range(random.randint(3, 5)):
            img[(y - i) % T][(x + i // 2) % T] = 8 + min(4, i + 1)
            img[(y - i) % T][(x + i // 2 + 1) % T] = 13 + (i == 0)
        img[(y - 5) % T][(x + 2) % T] = 15
    return pal, img


def bedrock():
    pal = shades((10, 10, 14), (70, 70, 80), 8)
    return pal, speckle(blank(), 0, 7, 0.0)


def brick():
    pal = shades((120, 150, 190), (235, 245, 255), 7) + [(90, 110, 140)]
    img = speckle(blank(), 3, 6, 0.2)
    for y in range(T):
        for x in range(T):
            off = 0 if (y // 4) % 2 == 0 else 4
            if y % 4 == 3 or (x + off) % 8 == 7:
                img[y][x] = 7                           # grout
            elif y % 4 == 0:
                img[y][x] = 6                           # lit top edge of each brick
    return pal, img


def blue_ice():
    """Glacier ice: deep blue, packed, with pale air-bubble flecks and long horizontal bands."""
    pal = shades((20, 50, 120), (90, 160, 230), 7) + [(190, 230, 255)]
    img = speckle(blank(), 1, 4, 0.7)
    for y in (3, 10):                                   # pressure bands
        for x in range(T):
            img[(y + (x // 5) % 2) % T][x] = 5
    for _ in range(7):
        img[random.randrange(T)][random.randrange(T)] = random.choice((6, 7))
    return pal, img


def log_side():
    pal = shades((36, 24, 18), (110, 80, 56), 7) + [(220, 230, 240)]
    img = blank()
    for x in range(T):
        col = random.choice((1, 2, 2, 3, 4))
        for y in range(T):
            img[y][x] = max(0, min(6, col + random.choice((0, 0, 0, 1, -1))))
    for x in range(0, T, random.choice((3, 4))):        # deep furrows in the bark
        for y in range(T):
            img[y][x] = 0
    for _ in range(4):                                  # frost caught in the bark
        x, y = random.randrange(T), random.randrange(T)
        img[y][x] = 7
    return pal, img


def log_top():
    pal = shades((60, 40, 26), (180, 140, 96), 7) + [(36, 24, 18)]
    img = blank()
    for y in range(T):
        for x in range(T):
            d = ((x - 7.5) ** 2 + (y - 7.5) ** 2) ** 0.5
            img[y][x] = 7 if d > 6.8 else 2 + int(d) % 3 * 2 if int(d * 1.3) % 2 else 3 + int(d) % 2
    return pal, img


def needles():
    """Spruce needles under snow: dark green clumps, snow lying on their upper edges."""
    pal = shades((10, 34, 26), (40, 96, 64), 6) + [(200, 220, 235), (245, 250, 255)]
    img = speckle(blank(), 0, 5, 0.2)
    for _ in range(9):
        x, y = random.randrange(T), random.randrange(T)
        for i in range(random.randint(2, 4)):
            img[y][(x + i) % T] = random.choice((6, 7))
    return pal, img


MAKERS = [stone, dirt, snow, snow_side, ice,
          lambda: ore([(20, 20, 24), (36, 36, 40), (14, 14, 18), (50, 50, 56)]),
          lambda: ore([(200, 150, 30), (250, 210, 70), (160, 110, 20), (255, 240, 150)]),
          crystal, bedrock, brick, blue_ice, log_side, log_top, needles]


def rgb15(c):
    v = (c[0] >> 3) | (c[1] >> 3) << 5 | (c[2] >> 3) << 10
    return v or 0x0421                                  # 0 would be transparent


def main():
    out = sys.argv[1]
    tiles = [m() for m in MAKERS]
    assert len(tiles) == len(TILES)
    strip = bytearray(128 * T)                          # 256 texels x 16 rows, 4bpp
    cluts = []
    for t, (pal, img) in enumerate(tiles):
        assert len(pal) <= 16, (TILES[t], len(pal))
        pal = pal + [pal[-1]] * (16 - len(pal))
        cluts += [rgb15(c) for c in pal]
        for y in range(T):
            for x in range(0, T, 2):
                strip[y * 128 + t * 8 + x // 2] = (img[y][x] & 15) | (img[y][x + 1] & 15) << 4
    cluts += [0x0421] * (256 - len(cluts))
    words = struct.unpack(f"<{len(strip) // 4}I", strip)
    cw = struct.unpack("<128I", struct.pack("<256H", *cluts))
    with open(out, "w") as f:
        f.write("/* Generated by psx/apps/frostdelve/assets.py: do not edit. */\n")
        for i, n in enumerate(TILES):
            f.write(f"#define TILE_{n} {i}\n")
        f.write(f"#define N_TILES {len(TILES)}\n")
        f.write("static u32 tile_strip[512] = {\n")
        for i in range(0, 512, 8):
            f.write("    " + ", ".join(f"0x{w:08X}" for w in words[i:i + 8]) + ",\n")
        f.write("};\nstatic u32 tile_cluts[128] = {\n")
        for i in range(0, 128, 8):
            f.write("    " + ", ".join(f"0x{w:08X}" for w in cw[i:i + 8]) + ",\n")
        f.write("};\n")
    if "--png" in sys.argv:
        from PIL import Image
        im = Image.new("RGB", (T * len(tiles), T))
        for t, (pal, img) in enumerate(tiles):
            for y in range(T):
                for x in range(T):
                    im.putpixel((t * T + x, y), pal[img[y][x]])
        im.resize((T * len(tiles) * 6, T * 6), Image.NEAREST).save(sys.argv[sys.argv.index("--png") + 1])
    print(f"{out}: {len(tiles)} tiles")


if __name__ == "__main__":
    main()
