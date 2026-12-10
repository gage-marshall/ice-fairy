/*
 * Bounce the Square: the screensaver joke, then a GPU benchmark.
 *
 * One big square with a nine on it drifts around and bounces off the edges; hitting a corner exactly
 * gets a celebration. X adds more squares, triangle cycles the blend mode, up/down sizes them, and
 * SELECT ramps the count automatically until the frame rate drops, then reports the most squares that
 * still run at 60. Root counter 1 splits each frame into CPU time (building the list) and GPU time
 * (drawing it), so the HUD can say which one gave out first. PCSX-Redux draws for free, so its number is
 * really the CPU's (or the packet buffer's); real silicon is the interesting run.
 */
#include "gpu.h"
#include "pad.h"

extern int printf(char *fmt, ...);

#define MAXSQ     2000              /* 9 words each: 18000 of the packet buffer's 24576 */
#define HERO      44
#define FP        16                /* positions in 1/16 px */
#define LINES     263               /* one NTSC frame in scanlines */
#define HBLANK_HZ 15734
#define NCONF     64

#define XY(x, y)  ((u32)(y) << 16 | ((x) & 0xFFFF))

typedef struct {
    short x, y, dx, dy;             /* 1/16 px */
    u32 c0, cm, c1;                 /* light, middle and dark corners (set on a bounce, not per frame) */
} SQ;

static SQ sq[MAXSQ];
static int n, size;

typedef struct { short x, y, dx, dy, life; u32 c; } CONF;
static CONF conf[NCONF];

static int sizes[5] = { 4, 8, 16, 32, 64 };
static int blends[5] = { BLEND_NONE, BLEND_HALF, BLEND_ADD, BLEND_SUB, BLEND_QUART };
static char *blend_names[5] = { "opaque", "half", "add", "subtract", "quarter" };

static u32 vivid(int h)             /* a bright colour around the wheel, h in 0..255 */
{
    static u32 wheel[7];
    int i = (h & 255) * 6, k = i >> 8, t = i & 255;

    wheel[0] = RGB(255, 60, 60);
    wheel[1] = RGB(255, 220, 40);
    wheel[2] = RGB(60, 230, 90);
    wheel[3] = RGB(40, 220, 255);
    wheel[4] = RGB(90, 110, 255);
    wheel[5] = RGB(240, 80, 255);
    wheel[6] = wheel[0];
    return lerp_rgb(wheel[k], wheel[k + 1], t);
}

static void paint(SQ *s, int h)
{
    s->c0 = vivid(h);
    s->c1 = lerp_rgb(s->c0, RGB(0, 0, 0), 120);
    s->cm = lerp_rgb(s->c0, s->c1, 128);
}

static int sdim(int i) { return i == 0 ? HERO : size; }

static void spawn(int i)
{
    SQ *s = &sq[i];
    int d = sdim(i), sp;

    s->x = (rnd() % (SCREEN_W - d)) * FP;
    s->y = (rnd() % (SCREEN_H - d)) * FP;
    sp = 8 + rnd() % 40;                        /* 0.5 .. 3 px a frame */
    s->dx = rnd() & 1 ? sp : -sp;
    sp = 8 + rnd() % 40;
    s->dy = rnd() & 1 ? sp : -sp;
    paint(s, rnd());
}

static void set_count(int want)
{
    if (want < 1)
        want = 1;
    if (want > MAXSQ)
        want = MAXSQ;
    while (n < want)
        spawn(n++);
    n = want;
}

/* move one square; returns bit 0 for an x bounce, bit 1 for a y bounce */
static int step(SQ *s, int d)
{
    int b = 0, maxx = (SCREEN_W - d) * FP, maxy = (SCREEN_H - d) * FP;

    s->x += s->dx;
    s->y += s->dy;
    if (s->x < 0) { s->x = -s->x; s->dx = -s->dx; b |= 1; }
    if (s->x > maxx) { s->x = 2 * maxx - s->x; s->dx = -s->dx; b |= 1; }
    if (s->y < 0) { s->y = -s->y; s->dy = -s->dy; b |= 2; }
    if (s->y > maxy) { s->y = 2 * maxy - s->y; s->dy = -s->dy; b |= 2; }
    return b;
}

static void square(SQ *s, int d, int semi)
{
    u32 *p = prim(8);
    int x = s->x / FP, y = s->y / FP;

    if (!p)
        return;
    p[0] = 0x38000000 | semi | s->c0;           /* gouraud quad: lit from the top left */
    p[1] = XY(x, y);
    p[2] = s->cm;
    p[3] = XY(x + d, y);
    p[4] = s->cm;
    p[5] = XY(x, y + d);
    p[6] = s->c1;
    p[7] = XY(x + d, y + d);
}

static void confetti(int cx, int cy)       /* a burst from a corner, aimed into the screen */
{
    int i, a, sp, sx = cx < SCREEN_W / 2 ? 1 : -1, sy = cy < SCREEN_H / 2 ? 1 : -1;

    for (i = 0; i < NCONF; i++) {
        a = rnd() & 63;                         /* a quarter turn: the corner's opening */
        sp = 24 + rnd() % 72;
        conf[i].x = cx * FP;
        conf[i].y = cy * FP;
        conf[i].dx = sx * icos(a) * sp / 4096;
        conf[i].dy = sy * isin(a) * sp / 4096 - (sy < 0 ? 24 : 0);
        conf[i].life = 60 + rnd() % 40;
        conf[i].c = vivid(rnd());
    }
}

static void sint_into(char *d, int v)
{
    char t[12];
    int k = 0;

    if (v < 0) { *d++ = '-'; v = -v; }
    do { t[k++] = '0' + v % 10; v /= 10; } while (v);
    while (k)
        *d++ = t[--k];
    *d = 0;
}

static char *cat(char *d, char *s)
{
    while (*s)
        *d++ = *s++;
    *d = 0;
    return d;
}

static char *cat_int(char *d, int v)
{
    sint_into(d, v);
    while (*d)
        d++;
    return d;
}

static char *cat_fix1(char *d, int v10)     /* v10 / 10 with one decimal */
{
    d = cat_int(d, v10 / 10);
    *d++ = '.';
    *d++ = '0' + v10 % 10;
    *d = 0;
    return d;
}

void bounce(void)
{
    static char line[96], best[96];
    u32 now, frame_lines, avg_lines = LINES * 16;
    int i, b, bl = 0, si = 2, corners = 0, xflash = -99, yflash = -99, cel = 0, flash = 0;
    int ramp = 0, ramp_step = 0, drops = 0, window = 0, refine = 0, best_n = 0, fps10, gpu_pct, cpu_pct;
    int hold = 0, semi, d;
    char *p;

    n = 0;
    size = sizes[si];
    set_count(1);
    /* the hero's first corner: unfolded, x0 + 20t = 4416a and y0 + 20t = 3136b, so 4416a - 3136b = x0 - y0;
       a = 5, b = 7 gives 128, at t = 1072 frames (~18 s) */
    sq[0].x = 40 * FP;
    sq[0].y = 32 * FP;
    sq[0].dx = 20;
    sq[0].dy = 20;
    paint(&sq[0], 140);
    for (i = 0; i < NCONF; i++)
        conf[i].life = 0;
    best[0] = 0;
    pad_poll();

    for (;;) {
        pad_poll();
        if (pad_pressed & (PAD_CIRCLE | PAD_START))
            break;
        frame_begin(RGB(4, 6, 20));             /* from here to frame_end counts as CPU time */

        /* ------------------------------------------------------------------------- controls */
        if (pad_held & PAD_CROSS) {             /* hold to add: faster the longer it's held */
            hold++;
            set_count(n + (hold < 30 ? (hold == 1) : hold < 90 ? 2 : 8));
            ramp = 0;
        } else
            hold = 0;
        if (pad_held & PAD_SQUARE) {
            set_count(n - (n > 64 ? 8 : 1));
            ramp = 0;
        }
        if (pad_pressed & PAD_TRIANGLE)
            bl = (bl + 1) % 5;
        if ((pad_pressed & PAD_UP) && si < 4)
            size = sizes[++si];
        if ((pad_pressed & PAD_DOWN) && si > 0)
            size = sizes[--si];
#ifdef BOUNCE_BENCH
        if (frame_count == 30)                  /* test builds: start the benchmark by itself */
            pad_pressed |= PAD_SELECT;
#endif
        if (pad_pressed & PAD_SELECT) {         /* benchmark: ramp until frames drop */
            ramp = 1;
            ramp_step = 4;
            drops = window = refine = 0;
            set_count(1);
            best[0] = 0;
        }

        /* ----------------------------------------------------------------------- timing */
        now = frame_count;
        frame_lines = frame_cpu_lines + frame_gpu_lines;    /* the last frame's work */
        if (frame_lines < LINES)
            frame_lines = LINES;                /* vsync-bound: a full frame */
        avg_lines += frame_lines - avg_lines / 16;          /* x16, ~16-frame average */
        fps10 = HBLANK_HZ * 10 * 16 / avg_lines;
        gpu_pct = frame_gpu_lines * 100 / LINES;
        cpu_pct = frame_cpu_lines * 100 / LINES;

        if (ramp && now > 2) {
            window++;
            if (frame_cpu_lines + frame_gpu_lines >= LINES)
                drops++;
            if (!refine) {                      /* grow fast until a frame misses */
                if (drops) {
                    refine = 1;
                    set_count(n * 7 / 8);
                    drops = window = 0;
                } else if (n >= MAXSQ) {
                    ramp = 0;
                    best_n = MAXSQ;
                } else {
                    set_count(n + ramp_step);
                    if (ramp_step < 32)
                        ramp_step++;
                }
            } else if (window >= 20) {          /* then one at a time, 20 clean frames each */
                if (drops || n >= MAXSQ) {
                    ramp = 0;
                    best_n = drops ? n - 1 : n;
                    set_count(best_n);
                } else
                    set_count(n + 1);
                drops = window = 0;
            }
            if (!ramp) {
                p = cat(best, "Best at 60 fps: ");
                p = cat_int(p, best_n);
                p = cat(p, best_n >= MAXSQ ? "+ squares (buffer full)" : " squares");
                printf("bounce: %d%s squares of %d px at 60 fps, blend %s (cpu %d%%, gpu %d%% of a frame)\n",
                       best_n, best_n >= MAXSQ ? "+" : "", size, blend_names[bl], cpu_pct, gpu_pct);
            }
        }

        /* ------------------------------------------------------------------------ physics */
        b = step(&sq[0], HERO);
        if (b & 1)
            xflash = now;
        if (b & 2)
            yflash = now;
        if (b) {
            paint(&sq[0], rnd());
            if (xflash - yflash < 3 && yflash - xflash < 3) {   /* both walls within 3 frames */
                corners++;
                cel = 120;
                flash = 12;
                xflash = yflash = -99;
                confetti(sq[0].x / FP + (sq[0].dx < 0 ? HERO : 0), sq[0].y / FP + (sq[0].dy < 0 ? HERO : 0));
                printf("bounce: corner %d at frame %d\n", corners, (int)now);
            }
        }
        for (i = 1; i < n; i++)
            if (step(&sq[i], size))
                paint(&sq[i], (sq[i].x + sq[i].y) >> 4);
        for (i = 0; i < NCONF; i++)
            if (conf[i].life) {
                conf[i].life--;
                conf[i].x += conf[i].dx;
                conf[i].y += conf[i].dy;
                conf[i].dy += 3;                /* gravity */
            }

        /* ------------------------------------------------------------------------- draw */
        semi = blends[bl] >= 0 ? 0x02000000 : 0;
        if (blends[bl] >= 0)
            blend_mode(blends[bl]);
        for (i = n - 1; i >= 1; i--)            /* the crowd, then the hero on top */
            square(&sq[i], size, semi);
        square(&sq[0], HERO, 0);
        d = text_width(CH_NINE, 2);
        text(sq[0].x / FP + (HERO - d) / 2, sq[0].y / FP + 6, CH_NINE, 2,
             RGB(255, 255, 255), RGB(200, 230, 255), BLEND_NONE);

        for (i = 0; i < NCONF; i++)
            if (conf[i].life)
                rect(conf[i].x / FP, conf[i].y / FP, 3, 3, conf[i].c, BLEND_NONE);
        if (flash) {
            rect(0, 0, SCREEN_W, SCREEN_H, RGB(flash * 10, flash * 10, flash * 10), BLEND_ADD);
            flash--;
        }
        if (cel) {
            /* glyph colours above 0x80 saturate to white: halve the rainbow to keep it */
            text_outline((SCREEN_W - text_width("CORNER!", 3)) / 2, 92, "CORNER!", 3,
                         RGB(128, 128, 128), (vivid(frame_count * 4) >> 1) & 0x7F7F7F, RGB(4, 8, 28), 4,
                         frame_count * 8);
            cel--;
        }

        /* HUD */
        rect(0, 0, SCREEN_W, 18, RGB(0, 4, 16), BLEND_HALF);
        p = cat_int(line, n);
        p = cat(p, n == 1 ? " square   " : " squares   ");
        p = cat_int(p, size);
        p = cat(p, " px   ");
        p = cat(p, blend_names[bl]);
        text(8, 3, line, 1, RGB(220, 235, 255), RGB(150, 180, 220), BLEND_NONE);
        p = cat(line, "corners ");
        cat_int(p, corners);
        text(SCREEN_W - 8 - text_width(line, 1), 3, line, 1, RGB(255, 225, 150), RGB(230, 160, 80), BLEND_NONE);

        rect(0, 204, SCREEN_W, 36, RGB(0, 4, 16), BLEND_HALF);
        p = cat_fix1(line, fps10);
        p = cat(p, " fps   cpu ");
        p = cat_int(p, cpu_pct);
        p = cat(p, "%   gpu ");
        p = cat_int(p, gpu_pct);
        p = cat(p, "%");
        if (ramp)
            cat(p, "   ramping...");
        text(8, 207, line, 1, fps10 >= 595 ? RGB(150, 255, 170) : RGB(255, 150, 120),
             fps10 >= 595 ? RGB(90, 200, 120) : RGB(220, 90, 70), BLEND_NONE);
        if (best[0])
            text(SCREEN_W - 8 - text_width(best, 1), 207, best, 1, RGB(255, 225, 150), RGB(230, 160, 80),
                 BLEND_NONE);
        text(8, 224, "\201 Add  \206 Remove  \207 Blend  \204 Size  SELECT Benchmark  \202 Back", 1,
             RGB(150, 180, 220), RGB(110, 140, 190), BLEND_NONE);
        frame_end();
    }
}
