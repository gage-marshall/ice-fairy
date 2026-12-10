/*
 * Freeze the Frogs.
 *
 * Frogs ride lily pads that drift across six lanes of a pond and hop lane by lane towards the shore,
 * where Cirno stands. Her ice shot freezes a frog into a block that slides back up the pond, freezing
 * every frog it touches on the way (a chain: each link scores double the last) until it shatters at
 * the far bank. Frozen frogs fill the Perfect Freeze meter; when it is full, square freezes the whole
 * pond at once. Three frogs ashore and it is over. The best score is saved to the memory card in
 * slot 1 as a real save file (it shows in the BIOS memory card manager, icon and all).
 *
 * Everything is drawn with primitives (no sprites); the sound effects are synthesized at build time
 * (tools/mkfrogs.py) and played by spu.c. -DFROGS_TEST plays by itself: it aims and fires for 40 s,
 * then lets the frogs win, so a test run covers play, game over and the save.
 */
#include "gpu.h"
#include "pad.h"
#include "spu.h"
#include "save.h"
#include "frogs_data.h"

extern int printf(char *fmt, ...);

#define FP       16
#define LANES    6
#define NPAD     4
#define LANE_Y(l) (46 + (l) * 25)
#define SHORE_Y  196
#define CIRNO_Y  228                    /* her feet */
#define MAXF     16
#define MAXB     24
#define MAXP     96
#define MAXS     4
#define MAXPOP   8
#define SFX_BASE 0x1010                 /* SPU RAM: past the reserved capture buffers */
#define SAVE_NAME "BACIRNO-FROGS"

/* --------------------------------------------------------------------------------- the pond */
static int pad_x[LANES][NPAD];          /* centres, 1/16 px */
static int lane_v[LANES];

typedef struct {
    int state;                          /* 0 none, 1 sitting, 2 hopping, 3 ashore */
    int lane, pad, tpad;                /* where it sits / is hopping to */
    int x, y;                           /* 1/16 px while hopping or ashore */
    int t, wait, gold, blink;
    int x0, y0;
} FROG;
static FROG frog[MAXF];

typedef struct { int on, x, y, chain, gold, spin; } BLOCK;
static BLOCK block[MAXB];

typedef struct { int life, x, y, dx, dy, kind; u32 c; } PART;
static PART part[MAXP];

typedef struct { int on, x, y; } SHOT;
static SHOT shot[MAXS];

typedef struct { int life, x, y; char s[12]; } POP;
static POP pop[MAXPOP];

static int ripx[20], ripy[20];

/* --------------------------------------------------------------------------------- the game */
static int score, best, level, lives, frozen, meter, cirno_x, cool, shake, flash, banner_t, best_chain;
static int throw_t, spawn_t, ashore_t, card_state;
static char banner[24];
static u32 savebuf[32];                 /* 128 bytes: 'FROG', best, best level, best chain, games */
static int sfx_ready;

/* ------------------------------------------------------------------------------ small things */
static char *cat(char *d, char *s) { while (*s) *d++ = *s++; *d = 0; return d; }

static char *cat_int(char *d, int v)
{
    char t[12];
    int k = 0;
    do { t[k++] = '0' + v % 10; v /= 10; } while (v);
    while (k)
        *d++ = t[--k];
    *d = 0;
    return d;
}

static int semis[13] = { 4096, 4340, 4598, 4871, 5161, 5468, 5793, 6137, 6502, 6889, 7298, 7732, 8192 };

static void sfx(int n, int semitone, int x)        /* x: screen position, for the pan */
{
    int p = SFX_RATE_PITCH, k = semitone;

    if (!sfx_ready)
        return;
    while (k >= 12) { p *= 2; k -= 12; }
    p = p * semis[k] / 4096;
    spu_play(SFX_BASE + sfx_off[n], p, 0x3000, (x - SCREEN_W / 2) * 3 / 4);
}

static void popup(int x, int y, char *s)
{
    int i;
    for (i = 0; i < MAXPOP; i++)
        if (!pop[i].life) {
            pop[i].life = 45;
            pop[i].x = x;
            pop[i].y = y;
            cat(pop[i].s, s);
            return;
        }
}

static void burst(int x, int y, int n, int kind)    /* kind 0 ice shards, 1 water, 2 sparkle */
{
    int i, a, sp;

    for (i = 0; i < MAXP && n > 0; i++)
        if (!part[i].life) {
            a = rnd() & 255;
            sp = 16 + rnd() % (kind == 1 ? 40 : 56);
            part[i].x = x * FP;
            part[i].y = y * FP;
            part[i].dx = icos(a) * sp / 4096;
            part[i].dy = isin(a) * sp / 4096 - (kind == 1 ? 40 : 20);
            part[i].life = 20 + rnd() % 25;
            part[i].kind = kind;
            part[i].c = kind == 1 ? RGB(90, 150, 230) : kind == 2 ? RGB(255, 255, 255)
                      : (rnd() & 1) ? RGB(170, 230, 255) : RGB(230, 250, 255);
            n--;
        }
}

static void set_lanes(void)
{
    int l, base = 6 + level * 2;

    for (l = 0; l < LANES; l++)
        lane_v[l] = (l & 1 ? -1 : 1) * (base + (l % 3) * 3);
}

static int pad_taken(int l, int p, int self)
{
    int i;
    for (i = 0; i < MAXF; i++)
        if (i != self && ((frog[i].state == 1 && frog[i].lane == l && frog[i].pad == p) ||
                          (frog[i].state == 2 && frog[i].lane + 1 == l && frog[i].tpad == p)))
            return 1;
    return 0;
}

static int frog_wait(int gold)
{
    int lo = 90 - level * 6, span = 110 - level * 8;
    return (lo + (int)(rnd() % span)) * (gold ? 2 : 3) / 3;
}

static void new_game(void)
{
    int l, p, i;

    score = frozen = meter = shake = flash = banner_t = best_chain = throw_t = ashore_t = 0;
    level = 1;
    lives = 3;
    cirno_x = SCREEN_W / 2;
    cool = 0;
    spawn_t = 20;
    set_lanes();
    for (l = 0; l < LANES; l++)
        for (p = 0; p < NPAD; p++)
            pad_x[l][p] = (p * 92 + l * 37 + 20) * FP;
    for (i = 0; i < MAXF; i++) frog[i].state = 0;
    for (i = 0; i < MAXB; i++) block[i].on = 0;
    for (i = 0; i < MAXP; i++) part[i].life = 0;
    for (i = 0; i < MAXS; i++) shot[i].on = 0;
    for (i = 0; i < MAXPOP; i++) pop[i].life = 0;
    for (i = 0; i < 20; i++) {
        ripx[i] = rnd() % SCREEN_W;
        ripy[i] = 22 + rnd() % (SHORE_Y - 26);
    }
}

/* ------------------------------------------------------------------------------- frog logic */
static int frog_px(FROG *f) { return f->state == 1 ? pad_x[f->lane][f->pad] / FP : f->x / FP; }
static int frog_py(FROG *f) { return f->state == 1 ? LANE_Y(f->lane) - 3 : f->y / FP; }

static void spawn(void)
{
    int i, p, k, n = 0, max = 5 + level * 2;

    for (i = 0; i < MAXF; i++)
        if (frog[i].state)
            n++;
    if (n >= max || n >= MAXF)
        return;
    for (k = 0, p = rnd() % NPAD; k < NPAD; k++, p = (p + 1) % NPAD)     /* any free pad on screen */
        if (pad_x[0][p] >= 24 * FP && pad_x[0][p] <= 296 * FP && !pad_taken(0, p, -1))
            break;
    if (k == NPAD)
        return;
    for (i = 0; i < MAXF; i++)
        if (!frog[i].state) {
            frog[i].state = 1;
            frog[i].lane = 0;
            frog[i].pad = p;
            frog[i].gold = rnd() % 10 == 0;
            frog[i].wait = frog_wait(frog[i].gold);
            frog[i].blink = rnd() % 200;
            burst(pad_x[0][p] / FP, LANE_Y(0), 6, 1);
            return;
        }
}

static void update_frogs(void)
{
    int i, p, best_p, d, bd, x1, y1, t;
    FROG *f;

    for (i = 0; i < MAXF; i++) {
        f = &frog[i];
        if (f->blink-- <= 0)
            f->blink = 150 + rnd() % 200;
        if (f->state == 1 && --f->wait <= 0) {
            if (f->lane == LANES - 1) {                     /* last lane: for the shore */
                f->state = 2;
                f->tpad = -1;
            } else {
                best_p = -1;
                bd = 34 * FP;
                for (p = 0; p < NPAD; p++) {
                    d = pad_x[f->lane + 1][p] - pad_x[f->lane][f->pad];
                    if (d < 0) d = -d;
                    if (d < bd && !pad_taken(f->lane + 1, p, i)) {
                        bd = d;
                        best_p = p;
                    }
                }
                if (best_p < 0) {
                    f->wait = 12;                           /* nowhere to land yet */
                    continue;
                }
                f->state = 2;
                f->tpad = best_p;
            }
            f->x0 = pad_x[f->lane][f->pad];
            f->y0 = (LANE_Y(f->lane) - 3) * FP;
            f->x = f->x0;
            f->y = f->y0;
            f->t = 0;
            if (rnd() % 4 == 0)
                sfx(SFX_CROAK, f->gold ? 5 : rnd() % 3, f->x0 / FP);
        } else if (f->state == 2) {
            t = ++f->t;
            if (f->tpad < 0) {
                x1 = f->x0;
                y1 = (SHORE_Y + 8) * FP;
            } else {
                x1 = pad_x[f->lane + 1][f->tpad];
                y1 = (LANE_Y(f->lane + 1) - 3) * FP;
            }
            f->x = f->x0 + (x1 - f->x0) * t / 22;
            f->y = f->y0 + (y1 - f->y0) * t / 22 - isin(t * 128 / 22) * 14 * FP / 4096;
            if (t >= 22) {
                if (f->tpad < 0) {                          /* ashore */
                    f->state = 3;
                    f->t = 0;
                    f->x = x1;
                    f->y = y1;
                    lives--;
                    shake = 12;
                    ashore_t = 70;
                    sfx(SFX_SPLASH, 0, x1 / FP);
                    sfx(SFX_CROAK, -0, x1 / FP);
                    burst(x1 / FP, SHORE_Y + 6, 14, 1);
                    printf("frogs: a frog made it ashore (%d lives left)\n", lives);
                } else {
                    f->state = 1;
                    f->lane++;
                    f->pad = f->tpad;
                    f->wait = frog_wait(f->gold);
                }
            }
        } else if (f->state == 3) {                         /* sits on the shore, then hops off */
            if (++f->t > 40) {
                f->y -= 0;
                f->x += (f->x0 < SCREEN_W * FP / 2 ? -3 : 3) * FP;
                if (f->x < -16 * FP || f->x > (SCREEN_W + 16) * FP)
                    f->state = 0;
            }
        }
    }
}

static void freeze(FROG *f, int chain, int x, int y)
{
    int i, pts, k;
    char s[12];

    for (i = 0; i < MAXB; i++)
        if (!block[i].on)
            break;
    if (i == MAXB)
        return;
    block[i].on = 1;
    block[i].x = x * FP;
    block[i].y = y * FP;
    block[i].chain = chain;
    block[i].gold = f->gold;
    block[i].spin = 0;
    f->state = 0;
    for (pts = 10, k = 1; k < chain && pts < 1280; k++)
        pts *= 2;
    if (f->gold)
        pts *= 5;
    score += pts;
    frozen++;
    meter += 6 + chain * 2;
    if (meter > 100)
        meter = 100;
    if (chain > best_chain)
        best_chain = chain;
    s[0] = '+';
    cat_int(s + 1, pts);
    popup(x, y - 10, s);
    if (chain >= 2) {
        cat(cat_int(banner, chain), " CHAIN!");
        banner_t = 50;
    }
    sfx(SFX_FREEZE, (chain - 1) * 2 > 24 ? 24 : (chain - 1) * 2, x);
    burst(x, y, f->gold ? 14 : 8, 2);
    if (frozen / 12 + 1 > level && level < 9) {
        level++;
        set_lanes();
        cat(cat_int(cat(banner, "LEVEL "), level), level == 9 ? ": the strongest" : "");
        banner_t = 90;
        sfx(SFX_LEVELUP, 0, SCREEN_W / 2);
        printf("frogs: level %d at score %d\n", level, score);
    }
}

static void update_blocks(void)
{
    int i, j, bx, by, fx, fy;
    BLOCK *b;

    for (i = 0; i < MAXB; i++) {
        b = &block[i];
        if (!b->on)
            continue;
        b->y -= 72;                                         /* 4.5 px a frame, up the pond */
        b->spin++;
        bx = b->x / FP;
        by = b->y / FP;
        for (j = 0; j < MAXF; j++) {
            if (frog[j].state != 1 && frog[j].state != 2)
                continue;
            fx = frog_px(&frog[j]);
            fy = frog_py(&frog[j]);
            if (fx - bx < 17 && bx - fx < 17 && fy - by < 12 && by - fy < 12)
                freeze(&frog[j], b->chain + 1, fx, fy);
        }
        if (by < 26) {                                      /* the far bank: shatter */
            b->on = 0;
            burst(bx, by, 16, 0);
            sfx(SFX_SHATTER, rnd() % 3, bx);
        }
    }
}

static void update_shots(void)
{
    int i, j, fx, fy;

    for (i = 0; i < MAXS; i++) {
        if (!shot[i].on)
            continue;
        shot[i].y -= 7;
        if (shot[i].y < 16) {
            shot[i].on = 0;
            continue;
        }
        for (j = 0; j < MAXF; j++) {
            if (frog[j].state != 1 && frog[j].state != 2)
                continue;
            fx = frog_px(&frog[j]);
            fy = frog_py(&frog[j]);
            if (fx - shot[i].x < 10 && shot[i].x - fx < 10 && fy - shot[i].y < 10 && shot[i].y - fy < 10) {
                freeze(&frog[j], 1, fx, fy);
                shot[i].on = 0;
                break;
            }
        }
    }
}

static void perfect_freeze(void)
{
    int i, k = 0;

    for (i = 0; i < MAXF; i++)
        if (frog[i].state == 1 || frog[i].state == 2)
            freeze(&frog[i], ++k, frog_px(&frog[i]), frog_py(&frog[i]));
    meter = 0;
    flash = 24;
    cat(banner, "PERFECT FREEZE!");
    banner_t = 80;
    sfx(SFX_PERFECT, 0, SCREEN_W / 2);
    printf("frogs: perfect freeze, %d frogs\n", k);
}

/* ---------------------------------------------------------------------------------- drawing */
static void draw_frog(int x, int y, int gold, int hop, int blink, int ice)
{
    u32 body = ice ? RGB(120, 200, 230) : gold ? RGB(250, 205, 60) : RGB(70, 190, 80);
    u32 edge = ice ? RGB(70, 140, 200) : gold ? RGB(190, 130, 20) : RGB(30, 115, 45);
    u32 belly = ice ? RGB(190, 235, 250) : gold ? RGB(255, 240, 160) : RGB(170, 230, 140);

    if (hop) {                                              /* legs out behind */
        tri(x - 6, y + 2, x - 11, y + 9, x - 3, y + 5, edge, BLEND_NONE);
        tri(x + 6, y + 2, x + 11, y + 9, x + 3, y + 5, edge, BLEND_NONE);
        ellipse(x, y, 7, 5, body, edge, BLEND_NONE);
    } else {
        ellipse(x - 6, y + 3, 4, 3, edge, edge, BLEND_NONE);
        ellipse(x + 6, y + 3, 4, 3, edge, edge, BLEND_NONE);
        ellipse(x, y, 8, 6, body, edge, BLEND_NONE);
    }
    ellipse(x, y + 2, 4, 3, belly, body, BLEND_NONE);
    ellipse(x - 4, y - 5, 3, 3, RGB(255, 255, 255), RGB(220, 220, 220), BLEND_NONE);
    ellipse(x + 4, y - 5, 3, 3, RGB(255, 255, 255), RGB(220, 220, 220), BLEND_NONE);
    if (blink < 8)
        rect(x - 6, y - 5, 12, 1, edge, BLEND_NONE);
    else if (ice) {
        rect(x - 5, y - 6, 2, 2, RGB(40, 80, 150), BLEND_NONE);
        rect(x + 3, y - 6, 2, 2, RGB(40, 80, 150), BLEND_NONE);
    } else {
        rect(x - 4, y - 5, 2, 2, RGB(10, 10, 20), BLEND_NONE);
        rect(x + 4, y - 5, 2, 2, RGB(10, 10, 20), BLEND_NONE);
    }
}

void draw_cirno(int x, int y, int throwing)          /* also the teacher in mathclass.c */
{
    int i, s = frame_count & 63, w;

    for (i = 0; i < 3; i++) {                               /* ice wings, shimmering */
        w = 8 + i * 4 + (isin(s * 4 + i * 40) * 2 / 4096);
        tri(x - 4, y - 16 + i * 4, x - 8 - w, y - 24 + i * 7, x - 6 - w / 2, y - 12 + i * 5,
            RGB(60, 120, 160), BLEND_ADD);
        tri(x + 4, y - 16 + i * 4, x + 8 + w, y - 24 + i * 7, x + 6 + w / 2, y - 12 + i * 5,
            RGB(60, 120, 160), BLEND_ADD);
    }
    rect(x - 4, y - 4, 2, 4, RGB(240, 230, 230), BLEND_NONE);   /* legs */
    rect(x + 2, y - 4, 2, 4, RGB(240, 230, 230), BLEND_NONE);
    tri_grad(x - 5, y - 16, x + 5, y - 16, x - 9, y - 3, RGB(80, 140, 255), RGB(80, 140, 255), RGB(40, 80, 200),
             BLEND_NONE);
    tri_grad(x + 5, y - 16, x + 9, y - 3, x - 9, y - 3, RGB(80, 140, 255), RGB(40, 80, 200), RGB(40, 80, 200),
             BLEND_NONE);
    rect(x - 6, y - 5, 12, 2, RGB(255, 255, 255), BLEND_NONE);  /* hem */
    if (throwing)                                           /* arm up */
        rect(x + 5, y - 24, 2, 9, RGB(255, 225, 205), BLEND_NONE);
    ellipse(x, y - 22, 8, 7, RGB(110, 180, 255), RGB(60, 120, 230), BLEND_NONE);   /* hair */
    ellipse(x, y - 21, 6, 5, RGB(255, 228, 210), RGB(240, 200, 180), BLEND_NONE);  /* face */
    ellipse(x, y - 26, 7, 3, RGB(110, 180, 255), RGB(70, 130, 235), BLEND_NONE);   /* fringe */
    rect(x - 3, y - 21, 2, 2, RGB(30, 60, 160), BLEND_NONE);
    rect(x + 2, y - 21, 2, 2, RGB(30, 60, 160), BLEND_NONE);
    tri(x, y - 29, x - 6, y - 33, x - 5, y - 27, RGB(70, 110, 255), BLEND_NONE);    /* bow */
    tri(x, y - 29, x + 6, y - 33, x + 5, y - 27, RGB(70, 110, 255), BLEND_NONE);
}

static void draw_pond(void)
{
    int l, p, i, x, y, ox = shake ? (int)(rnd() % 5) - 2 : 0;

    rect_vgrad(0, 0, SCREEN_W, SHORE_Y, RGB(8, 30, 70), RGB(16, 80, 110), BLEND_NONE);
    for (i = 0; i < 20; i++) {                              /* ripples */
        x = (ripx[i] + (frame_count >> 2) * (i & 1 ? 1 : -1)) % (SCREEN_W + 40);
        if (x < 0) x += SCREEN_W + 40;
        rect(x - 20 + ox, ripy[i], 14 + (i % 3) * 6, 1, RGB(18, 40, 50), BLEND_ADD);
    }
    for (l = 0; l < LANES; l++)
        for (p = 0; p < NPAD; p++) {
            x = pad_x[l][p] / FP + ox;
            y = LANE_Y(l) + 3;
            ellipse(x, y, 17, 7, RGB(60, 160, 70), RGB(25, 95, 45), BLEND_NONE);
            i = (y * 256) / SHORE_Y;                        /* the notch, in the water\047s colour here */
            tri(x + 4, y, x + 17, y - 3, x + 17, y, RGB(8 + 8 * i / 256, 30 + 50 * i / 256, 70 + 40 * i / 256),
                BLEND_NONE);
            if ((l + p) % 3 == 0)
                ellipse(x - 7, y - 1, 3, 2, RGB(255, 170, 210), RGB(230, 120, 170), BLEND_NONE);
        }
    rect_vgrad(0, SHORE_Y, SCREEN_W, SCREEN_H - SHORE_Y, RGB(215, 235, 255), RGB(150, 190, 235), BLEND_NONE);
    rect(0, SHORE_Y, SCREEN_W, 2, RGB(255, 255, 255), BLEND_NONE);
    for (i = 0; i < 12; i++)                                /* frost glints on the shore */
        rect((i * 53 + 17) % SCREEN_W, SHORE_Y + 6 + (i * 29) % 34, 2, 1, RGB(255, 255, 255), BLEND_NONE);
}

static void draw_world(void)
{
    int i, x, y, bx, by;
    FROG *f;
    char s[24];

    draw_pond();
    for (i = 0; i < MAXF; i++) {
        f = &frog[i];
        if (f->state == 1 || f->state == 3)
            draw_frog(frog_px(f), frog_py(f), f->gold, 0, f->blink, 0);
    }
    for (i = 0; i < MAXB; i++)                              /* ice blocks with their frogs */
        if (block[i].on) {
            bx = block[i].x / FP;
            by = block[i].y / FP;
            draw_frog(bx, by, 0, 0, 99, 1);
            rect_vgrad(bx - 11, by - 10, 22, 20, RGB(50, 90, 120), RGB(25, 55, 95), BLEND_ADD);
            rect(bx - 11, by - 10, 22, 1, RGB(200, 240, 255), BLEND_NONE);
            rect(bx - 11, by - 10, 1, 20, RGB(150, 210, 255), BLEND_NONE);
            rect(bx - 6 + (block[i].spin & 7), by - 7, 3, 1, RGB(255, 255, 255), BLEND_NONE);
        }
    for (i = 0; i < MAXF; i++)                              /* hoppers above everything on the water */
        if (frog[i].state == 2)
            draw_frog(frog[i].x / FP, frog[i].y / FP, frog[i].gold, 1, 99, 0);
    for (i = 0; i < MAXS; i++)
        if (shot[i].on) {
            ellipse(shot[i].x, shot[i].y, 3, 5, RGB(255, 255, 255), RGB(120, 200, 255), BLEND_NONE);
            rect(shot[i].x - 1, shot[i].y + 5, 2, 6, RGB(60, 110, 160), BLEND_ADD);
        }
    draw_cirno(cirno_x, CIRNO_Y, throw_t > 0);
    for (i = 0; i < MAXP; i++)
        if (part[i].life) {
            x = part[i].x / FP;
            y = part[i].y / FP;
            if (part[i].kind == 0)
                tri(x, y - 2, x + 2, y + 1, x - 2, y + 1, part[i].c, BLEND_NONE);
            else
                rect(x, y, 2, 2, part[i].c, part[i].kind == 2 ? BLEND_ADD : BLEND_NONE);
        }
    for (i = 0; i < MAXPOP; i++)
        if (pop[i].life)
            text_outline(pop[i].x - text_width(pop[i].s, 1) / 2, pop[i].y - (45 - pop[i].life) / 2, pop[i].s, 1,
                         RGB(128, 128, 128), RGB(110, 100, 60), RGB(10, 20, 40), 0, 0);
    if (flash) {
        rect(0, 0, SCREEN_W, SCREEN_H, RGB(flash * 8, flash * 9, flash * 10), BLEND_ADD);
    }

    /* HUD */
    rect(0, 0, SCREEN_W, 14, RGB(0, 6, 20), BLEND_HALF);
    cat_int(cat(s, "SCORE "), score);
    text(6, 2, s, 1, RGB(230, 240, 255), RGB(160, 190, 230), BLEND_NONE);
    cat_int(cat(s, "BEST "), best > score ? best : score);
    text(118, 2, s, 1, RGB(255, 225, 150), RGB(230, 160, 80), BLEND_NONE);
    cat_int(cat(s, "LV "), level);
    text(214, 2, s, 1, RGB(200, 230, 255), RGB(140, 180, 230), BLEND_NONE);
    for (i = 0; i < 3; i++)
        text(SCREEN_W - 46 + i * 14, 1, "\203", 1, i < lives ? RGB(200, 240, 255) : RGB(30, 40, 60),
             i < lives ? RGB(120, 200, 255) : RGB(20, 30, 50), BLEND_NONE);
    /* Perfect Freeze meter, on the shore */
    rect(8, SCREEN_H - 9, 102, 6, RGB(40, 60, 100), BLEND_NONE);
    rect_hgrad(9, SCREEN_H - 8, meter, 4, RGB(120, 220, 255), RGB(255, 255, 255), BLEND_NONE);
    if (meter >= 100 && (frame_count & 16))
        text(116, SCREEN_H - 13, "\206 PERFECT FREEZE!", 1, RGB(40, 80, 160), RGB(20, 40, 120), BLEND_NONE);
    if (banner_t)
        text_outline((SCREEN_W - text_width(banner, 2)) / 2, 82, banner, 2, RGB(128, 128, 128),
                     RGB(80, 110, 128), RGB(6, 16, 40), 2, frame_count * 6);
}

static void panel(int h, char **lines, u32 *cols, int n)
{
    int w = 260, x = (SCREEN_W - w) / 2, y = (SCREEN_H - h) / 2, i;

    rect(0, 0, SCREEN_W, SCREEN_H, RGB(30, 30, 30), BLEND_SUB);
    rect_vgrad(x, y, w, h, RGB(10, 26, 60), RGB(4, 10, 30), BLEND_NONE);
    rect(x, y, w, 1, RGB(120, 200, 255), BLEND_NONE);
    rect(x, y + h - 1, w, 1, RGB(60, 110, 170), BLEND_NONE);
    for (i = 0; i < n; i++)
        if (i == 0)
            text_outline((SCREEN_W - text_width(lines[0], 2)) / 2, y + 8, lines[0], 2, RGB(255, 255, 255),
                         RGB(150, 230, 255), RGB(4, 8, 28), 0, 0);
        else
            text((SCREEN_W - text_width(lines[i], 1)) / 2, y + 26 + i * 13, lines[i], 1, cols[i],
                 lerp_rgb(cols[i], RGB(0, 0, 0), 60), BLEND_NONE);
}

/* ---------------------------------------------------------------------------------- the card */
static void card_load(void)
{
    int r = save_load(0, SAVE_NAME, (unsigned char *)savebuf, sizeof savebuf);

    best = 0;
    card_state = r == -1 ? 0 : 1;                           /* 0 no card, 1 card */
    if (r == 0 && savebuf[0] == 0x474F5246)                 /* 'FROG' */
        best = savebuf[1];
    printf("frogs: memory card %s, best %d\n", r == -1 ? "absent" : r == -2 ? "has no save yet" : r ? "unreadable" : "read",
           best);
}

static char *card_save(void)
{
    int r;

    savebuf[0] = 0x474F5246;
    savebuf[1] = best;
    savebuf[2] = level;
    savebuf[3] = best_chain;
    savebuf[4]++;
    r = save_store(0, SAVE_NAME, save_title, icon_clut, icon_pix, (unsigned char *)savebuf, sizeof savebuf);
    printf("frogs: save to memory card 1: %d\n", r);
    return r == 0 ? "Saved to memory card 1." : r == -1 ? "No memory card: not saved." : r == -2 ? "Card full: not saved."
           : "Card error: not saved.";
}

/* ---------------------------------------------------------------------------------- the loop */
void frogs(void)
{
    static char l1[40], l2[40], l3[40], l4[48];
    static char *lines[8];
    static u32 cols[8];
    int state = 0, i, paused = 0, over_t = 0, record = 0, bot_t = 0, target, bestd, d;
    char *saved = "";

    frame_begin(RGB(4, 10, 30));
    text(100, 112, "Checking memory card...", 1, RGB(200, 220, 255), RGB(140, 170, 220), BLEND_NONE);
    frame_end();
    spu_init();
    spu_upload(SFX_BASE, sfx_data, SFX_BYTES);
    sfx_ready = 1;
    card_load();
    new_game();

    for (;;) {
        pad_poll();
#ifdef FROGS_TEST
        bot_t++;
        if (state != 1 && bot_t % 120 == 60)
            pad_pressed |= PAD_CROSS;                       /* start, and again after game over */
        if (state == 1) {
            pad_held &= ~(PAD_LEFT | PAD_RIGHT);
            target = -1;
            bestd = 9999;
            for (i = 0; i < MAXF; i++)                      /* the lowest frog */
                if ((frog[i].state == 1 || frog[i].state == 2) && SHORE_Y - frog_py(&frog[i]) < bestd) {
                    bestd = SHORE_Y - frog_py(&frog[i]);
                    target = frog_px(&frog[i]);
                }
            if (over_t < 40 * 60 && target >= 0) {
                d = target - cirno_x;
                if (d > 2) pad_held |= PAD_RIGHT;
                if (d < -2) pad_held |= PAD_LEFT;
                if (d < 6 && d > -6 && (bot_t & 7) == 0)
                    pad_pressed |= PAD_CROSS;
                for (d = 0, i = 0; i < MAXF; i++)
                    d += frog[i].state == 1 || frog[i].state == 2;
                if (meter >= 100 && d >= 5)
                    pad_pressed |= PAD_SQUARE;
            }
            over_t++;
        }
#endif
        if (state == 0) {                                   /* title */
            if (pad_pressed & (PAD_CIRCLE | PAD_START) && !(pad_pressed & PAD_CROSS))
                break;
            if (pad_pressed & PAD_CROSS) {
                new_game();
                state = 1;
                over_t = 0;
                continue;
            }
            frame_begin(0);
            draw_pond();
            draw_cirno(cirno_x, CIRNO_Y, 0);
            lines[0] = "Freeze the Frogs";
            lines[1] = "Left/Right: move.  \201: ice shot.";
            lines[2] = "Frozen frogs slide up the pond";
            lines[3] = "and freeze every frog they hit.";
            lines[4] = "\206: Perfect Freeze, when it is charged.";
            lines[5] = "Three frogs ashore and it is over.";
            cat_int(cat(l1, card_state ? "Best " : "No memory card.  Best "), best);
            lines[6] = l1;
            lines[7] = "\201 Start   \202 Back";
            for (i = 1; i < 8; i++)
                cols[i] = i == 6 ? RGB(255, 220, 140) : i == 7 ? RGB(160, 190, 230) : RGB(210, 225, 250);
            panel(146, lines, cols, 8);
            frame_end();
            continue;
        }

        if (state == 2) {                                   /* game over */
            if (pad_pressed & PAD_CROSS) {
                new_game();
                state = 1;
                over_t = 0;
                continue;
            }
            if (pad_pressed & (PAD_CIRCLE | PAD_START)) {
                state = 0;
                continue;
            }
        } else if (pad_pressed & PAD_START) {
            paused ^= 1;
        }
        if (paused) {
            if (pad_pressed & PAD_CIRCLE) {
                paused = 0;
                state = 0;
                continue;
            }
            frame_begin(0);
            draw_world();
            lines[0] = "Paused";
            lines[1] = "START Resume   \202 Quit";
            cols[1] = RGB(180, 205, 240);
            panel(60, lines, cols, 2);
            frame_end();
            continue;
        }

        /* --------------------------------------------------------------------- play */
        if (state == 1) {
            if (pad_held & PAD_LEFT)
                cirno_x -= 3;
            if (pad_held & PAD_RIGHT)
                cirno_x += 3;
            if (cirno_x < 14) cirno_x = 14;
            if (cirno_x > SCREEN_W - 14) cirno_x = SCREEN_W - 14;
            if (cool)
                cool--;
            if ((pad_pressed & PAD_CROSS || (pad_held & PAD_CROSS && !cool)) && !cool)
                for (i = 0; i < MAXS; i++)
                    if (!shot[i].on) {
                        shot[i].on = 1;
                        shot[i].x = cirno_x + 6;
                        shot[i].y = CIRNO_Y - 26;
                        cool = 14;
                        throw_t = 8;
                        sfx(SFX_SHOT, rnd() % 2, cirno_x);
                        break;
                    }
            if ((pad_pressed & PAD_SQUARE) && meter >= 100)
                perfect_freeze();
            if (--spawn_t <= 0) {
                spawn();
                spawn_t = 40 - level * 3 + rnd() % 30;
            }
        }
        for (i = 0; i < LANES; i++) {
            int p;
            for (p = 0; p < NPAD; p++) {
                pad_x[i][p] += lane_v[i];
                if (pad_x[i][p] > (SCREEN_W + 24) * FP) pad_x[i][p] -= (SCREEN_W + 48) * FP;
                if (pad_x[i][p] < -24 * FP) pad_x[i][p] += (SCREEN_W + 48) * FP;
            }
        }
        if (state == 1) {
            update_frogs();
            update_shots();
        }
        update_blocks();
        for (i = 0; i < MAXP; i++)
            if (part[i].life) {
                part[i].life--;
                part[i].x += part[i].dx;
                part[i].y += part[i].dy;
                part[i].dy += part[i].kind == 2 ? 1 : 4;
            }
        for (i = 0; i < MAXPOP; i++)
            if (pop[i].life)
                pop[i].life--;
        if (shake) shake--;
        if (flash) flash--;
        if (banner_t) banner_t--;
        if (throw_t) throw_t--;
        if (ashore_t) ashore_t--;

        if (state == 1 && lives <= 0 && !ashore_t) {        /* game over */
            state = 2;
            record = score > best;
            if (record)
                best = score;
            sfx(SFX_GAMEOVER, 0, SCREEN_W / 2);
            printf("frogs: game over, score %d, level %d, best chain %d%s\n", score, level, best_chain,
                   record ? " (new record)" : "");
            frame_begin(0);
            draw_world();
            frame_end();
            saved = record ? card_save() : "";
        }

        frame_begin(0);
        draw_world();
        if (state == 2) {
            lines[0] = "Game Over";
            cat_int(cat(l2, "Score "), score);
            lines[1] = l2;
            cat_int(cat(cat_int(cat(l3, "Level "), level), "   Best chain "), best_chain);
            lines[2] = l3;
            cat_int(cat(l4, "Best "), best);
            lines[3] = record ? "A new record!" : l4;
            lines[4] = saved;
            lines[5] = "\201 Again   \202 Title";
            cols[1] = RGB(230, 240, 255);
            cols[2] = RGB(190, 210, 240);
            cols[3] = RGB(255, 220, 140);
            cols[4] = RGB(170, 220, 190);
            cols[5] = RGB(160, 190, 230);
            panel(110, lines, cols, 6);
        }
        frame_end();
    }
    spu_stop_all();
}
