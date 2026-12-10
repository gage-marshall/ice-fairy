/*
 * Bad Apple!!: streams BADAPPLE.STR (tools/disc/mkstr.py) from the disc. XA audio plays through
 * the SPU by itself; video frames are run lists decoded into a 4bpp texture (320x240, a grey CLUT)
 * and drawn as two sprites. The clock is the CD: data sectors received -> stream sector -> the
 * frame due now, so picture and sound cannot drift apart.
 */
#include "gpu.h"
#include "pad.h"
#include "cd.h"

extern int printf(char *fmt, ...);

#define RING      128               /* data sectors; must match mkstr.py */
#define VID_X     768               /* the frame in VRAM: texture pages 12 and 13 */
#define VID_Y     0
#define CLUT_X    640
#define CLUT_Y    484
#define FRAME_MAX 32768

#define PAYLOAD   2044              /* each data sector: u32 0xBA000000 | index, then frame bytes */

static u32 ring[RING][512];
static long tag[RING];              /* which data sector each slot holds (-1: none) */
static u32 stage[512];
static u32 vbuf[320 * 240 / 8];     /* 4bpp, 8 pixels a word, texel 0 in the low nibble */
static u32 linear[FRAME_MAX / 4];
static u32 idx[8192];               /* the .idx file: header, then (u16 start, u16 bytes) a frame */
static long got;                    /* one past the highest data sector index seen */
static int lost;                    /* sectors skipped over (the index jumped) */

/* each sector names itself, so a dropped one costs one frame, not the rest of the stream */
static void service(void)
{
    long d;
    int j, slot;

    while (cd_stream_poll(stage)) {
        if ((stage[0] & 0xFF000000) != 0xBA000000)
            continue;                   /* not ours (past the end of the stream) */
        d = stage[0] & 0x00FFFFFF;
        slot = d % RING;
        for (j = 0; j < 512; j++)
            ring[slot][j] = stage[j];
        tag[slot] = d;
        if (d > got)
            lost += d - got;
        if (d + 1 > got)
            got = d + 1;
    }
}

static void decode(u8 *s, int n)
{
    u8 *e = s + n;
    u32 p = 0, *w, v, sh, m;
    int c, sym, len, batch = 0;

    while (s < e && p < 320 * 240) {
        c = *s++;
        sym = c >> 4;
        len = c & 15;
        if (len == 15) {
            len = *s++;
            if (len == 255) {
                len = s[0] | s[1] << 8;
                s += 2;
            } else
                len += 16;
        } else
            len++;
        if (p + len > 320 * 240)
            len = 320 * 240 - p;
        if (sym) {
            v = (sym - 1) * 0x11111111;
            while (len && (p & 7)) {            /* head: single pixels up to a word */
                sh = (p & 7) * 4;
                m = 15 << sh;
                vbuf[p >> 3] = (vbuf[p >> 3] & ~m) | (v & m);
                p++;
                len--;
            }
            w = vbuf + (p >> 3);
            while (len >= 8) {                  /* whole words */
                *w++ = v;
                p += 8;
                len -= 8;
            }
            while (len) {                       /* tail */
                sh = (p & 7) * 4;
                m = 15 << sh;
                vbuf[p >> 3] = (vbuf[p >> 3] & ~m) | (v & m);
                p++;
                len--;
            }
        } else
            p += len;
        if (++batch == 128) {                   /* keep up with the CD: a sector every 6.7 ms */
            batch = 0;
            service();
        }
    }
}

static void show_text(char *s, int y)
{
    text_outline((SCREEN_W - text_width(s, 1)) / 2, y, s, 1, RGB(255, 255, 255), RGB(200, 200, 200),
                 RGB(0, 0, 0), 0, 0);
}

void badapple(void)
{
    static u32 clut[16];
    int str_lba, str_size, idx_lba, idx_size, nframes, preroll, latency, levels;
    int decoded = -1, last_log = 0, vsync0, key, ok, broken = 0, skipped = 0, f, k, start, bytes, nsec, now, due, quit = 0, i;
    u16 *ix;
    u8 *dst;

    gpu_idle = 0;
    if (cd_find("BADAPPLE.IDX;1", &idx_lba, &idx_size) || cd_find("BADAPPLE.STR;1", &str_lba, &str_size)
        || idx_size > (int)sizeof idx || cd_read(idx_lba, (idx_size + 2047) / 2048, idx)) {
        printf("badapple: stream not found\n");
        return;
    }
    ix = (u16 *)idx;
    nframes = ix[2];
    preroll = ix[3];
    latency = ix[4];
    levels = ix[6];
    printf("badapple: %d frames, preroll %d, stream at %d\n", nframes, preroll, str_lba);

    for (i = 0; i < 16; i++) {                  /* grey ramp; bit 15 keeps black opaque */
        k = i < levels ? i * 31 / (levels - 1) : 31;
        ((u16 *)clut)[i] = 0x8000 | k | k << 5 | k << 10;
    }
    upload(CLUT_X, CLUT_Y, 16, 2, clut);
    for (i = 0; i < 320 * 240 / 8; i++)
        vbuf[i] = 0;
    upload(VID_X, VID_Y, 80, 240, vbuf);

    got = 0;
    lost = 0;
    for (i = 0; i < RING; i++)
        tag[i] = -1;
    cd_audio_on();
    if (cd_stream_start(str_lba)) {
        printf("badapple: stream start failed\n");
        return;
    }
    gpu_idle = service;
    vsync0 = frame_count;
    for (;;) {
        service();
        pad_poll();
        if (pad_pressed & (PAD_CIRCLE | PAD_START | PAD_TRIANGLE))
            quit = 1;
        now = got + got / 7;                    /* stream sector: 7 data, 1 audio */
        due = now < preroll + latency ? -1 : (now - preroll - latency) / 5;
        if (due >= nframes + 30 || quit)
            break;
        /* decode every frame up to the one due now (deltas: none can be skipped, so a frame
           missing a sector freezes the picture until the next keyframe) */
        while (decoded < due && decoded + 1 < nframes) {
            f = decoded + 1;
            start = ix[8 + 2 * f];
            bytes = ix[9 + 2 * f] & 0x7FFF;
            key = ix[9 + 2 * f] & 0x8000;
            nsec = (bytes + PAYLOAD - 1) / PAYLOAD;
            if (start + nsec > got)
                break;                          /* not here yet */
            if (bytes > FRAME_MAX)
                bytes = FRAME_MAX;
            ok = 1;
            dst = (u8 *)linear;
            for (k = 0; k < nsec; k++) {
                u8 *src = (u8 *)ring[(start + k) % RING] + 4;
                int j;
                if (tag[(start + k) % RING] != start + k) {
                    ok = 0;
                    break;
                }
                for (j = 0; j < PAYLOAD; j++)
                    dst[k * PAYLOAD + j] = src[j];
            }
            if (key && ok)
                broken = 0;
            if (!ok)
                broken = 1;
            if (!broken)
                decode(dst, bytes);
            else
                skipped++;
            decoded = f;
        }
        upload(VID_X, VID_Y, 80, 240, vbuf);
        frame_begin(0);
        sprite4(0, 0, 256, 240, VID_X, VID_Y, CLUT_X, CLUT_Y);
        sprite4(256, 0, 64, 240, VID_X + 64, VID_Y, CLUT_X, CLUT_Y);
        if (due >= 0 && due < 150) {            /* a title card over the first five seconds */
            show_text("Bad Apple!! feat. nomico", 100);
            show_text("Alstroemeria Records   PV: Anira", 114);
            show_text("\202 back", 224);
        }
        if (due > 0 && due % 900 == 0 && due != last_log) {
            last_log = due;
            printf("badapple: frame %d at vsync %d (%d errors, %d sectors lost, %d frames skipped)\n",
                   due, frame_count - vsync0, cd_errors, lost, skipped);
        }
        frame_end();
    }
    gpu_idle = 0;
    cd_stream_stop();
    printf("badapple: done (%d frames, %ld sectors, %d errors, %d lost, %d frames skipped)\n",
           decoded + 1, got, cd_errors, lost, skipped);
}
