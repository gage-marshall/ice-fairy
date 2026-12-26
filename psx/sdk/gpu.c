/*
 * GPU runtime (see gpu.h). VRAM: framebuffers at (0,0) and (0,240), the font texture at (640,0)
 * (texture page 10, 4bpp), its CLUT at (640,480).
 */
#include "gpu.h"
#include "sys.h"
#include "font_data.h"

#define GP0     (*(volatile u32 *)0x1F801810)
#define GP1     (*(volatile u32 *)0x1F801814)
#define GPUSTAT (*(volatile u32 *)0x1F801814)
#define D2_MADR (*(volatile u32 *)0x1F8010A0)
#define D2_BCR  (*(volatile u32 *)0x1F8010A4)
#define D2_CHCR (*(volatile u32 *)0x1F8010A8)
#define DPCR    (*(volatile u32 *)0x1F8010F0)
#define D6_MADR (*(volatile u32 *)0x1F8010E0)
#define D6_BCR  (*(volatile u32 *)0x1F8010E4)
#define D6_CHCR (*(volatile u32 *)0x1F8010E8)
#define I_STAT  (*(volatile u32 *)0x1F801070)
#define I_MASK  (*(volatile u32 *)0x1F801074)
#define T1_CNT  (*(volatile u32 *)0x1F801110)
#define T1_MODE (*(volatile u32 *)0x1F801114)

#define FONT_X  640
#define FONT_Y  0
#define CLUT_X  640
#define CLUT_Y  480
#define TPAGE(abr) ((FONT_X / 64) | (FONT_Y / 256) << 4 | ((abr) & 3) << 5)    /* 4bpp */
#define CLUT    ((CLUT_X / 16) | CLUT_Y << 6)

#ifndef PK_WORDS                        /* a program may set its own (SDK_CFLAGS=-DPK_WORDS=n, n a multiple of 2) */
#define PK_WORDS 65536                  /* 256 KB: two pipelined halves of about 2,000 textured quads */
#endif
static u32 pk_buf[PK_WORDS];
static u32 *pk, *pk_last;
static u32 *pk_base = pk_buf, *pk_end = pk_buf + PK_WORDS;    /* this frame's list: all of pk_buf, or half */
static int pipelined, half, interval = 1;
static u32 t_flip;
u32 frame_flip_lines;
static int back;                /* the buffer being drawn: 0 at y=0, 1 at y=240 */
u32 frame_count;
u32 frame_cpu_lines, frame_gpu_lines;
u32 boot_imask;
static int imask_saved;
static u32 t_begin;
void (*gpu_idle)(void);

static void gpu_wait(void)
{
    while (D2_CHCR & 0x01000000)
        if (gpu_idle)
            gpu_idle();
    while (!(GPUSTAT & 0x04000000))
        if (gpu_idle)
            gpu_idle();
}

/* Wait for VBlank. The kernel's interrupt handler acknowledges VBlank (root counter 3) whenever any
   interrupt passes through it, masked or not, so with the monitor's pipe interrupt busy the bit can be
   gone before we see it; under steady pipe traffic, every frame. A frame's worth of scanlines (263) in
   here without it means one went by unseen: stop waiting, a frame late at worst instead of forever. */
static void vsync(void)
{
    u32 t0 = T1_CNT;

    while (!(I_STAT & 1) && ((T1_CNT - t0) & 0xFFFF) < 264)
        if (gpu_idle)
            gpu_idle();
    I_STAT = ~1;
}

/* uploads put off to the frame's end, when the GPU has finished the last frame and not yet started
   this one: no wait for it. data must stay as it is until then */
#define LATER   8
static struct { short x, y, w, h; unsigned long *data; } later[LATER];
static int nlater;

static void do_upload(int x, int y, int w, int h, u32 *data);

void upload_later(int x, int y, int w, int h, u32 *data)
{
    int i;

    for (i = 0; i < nlater; i++)        /* a newer one for the same place replaces it */
        if (later[i].x == x && later[i].y == y && later[i].w == w && later[i].h == h) {
            later[i].data = data;
            return;
        }
    if (nlater == LATER) {
        do_upload(x, y, w, h, data);
        return;
    }
    later[nlater].x = (short)x, later[nlater].y = (short)y, later[nlater].w = (short)w, later[nlater].h = (short)h;
    later[nlater].data = data;
    nlater++;
}

void upload_flush(void)                 /* the put-off uploads now (waiting for the GPU) */
{
    int i;

    for (i = 0; i < nlater; i++)
        do_upload(later[i].x, later[i].y, later[i].w, later[i].h, later[i].data);
    nlater = 0;
}

static void flush_later(void)           /* with the GPU idle */
{
    int i;

    for (i = 0; i < nlater; i++)
        do_upload(later[i].x, later[i].y, later[i].w, later[i].h, later[i].data);
    nlater = 0;
}

void upload(int x, int y, int w, int h, u32 *data)   /* w in halfwords; w*h/2 words, a multiple of 16 */
{
    do_upload(x, y, w, h, data);
}

static void do_upload(int x, int y, int w, int h, u32 *data)
{
    gpu_wait();
    GP0 = 0x01000000;                       /* flush the texture cache */
    GP0 = 0xA0000000;                       /* CPU -> VRAM */
    GP0 = (y << 16) | x;
    GP0 = (h << 16) | w;
    D2_MADR = (u32)data;
    D2_BCR = ((w * h / 2 / 16) << 16) | 16;
    D2_CHCR = 0x01000201;                   /* to the GPU, sync mode 1 (blocks), start */
    gpu_wait();
}

void gpu_init(void)
{
    static u32 clut[16] = { 0x7FFF0000 };  /* entry 0 transparent, 1 white; a second row pads to 16 words */

    if (!imask_saved) {
        boot_imask = I_MASK;                /* for handing the machine back (reboot.c) */
        imask_saved = 1;
    }
    I_MASK = monitor_present() ? 0x400 : 0; /* the BIOS's handlers stay out: we poll. Under the monitor
                                               keep its IRQ10, so the host can still halt us */
    I_STAT = 0;
    DPCR |= 0x00000800;                     /* DMA channel 2 (GPU) on */
    GP1 = 0x00000000;                       /* reset */
    GP1 = 0x04000002;                       /* DMA direction: CPU -> GP0 */
    GP1 = 0x08000001;                       /* 320 wide, 240 lines, NTSC, 15-bit */
    GP1 = 0x06000000 | (0xC60 << 12) | 0x260;
    GP1 = 0x07000000 | (0x100 << 10) | 0x010;
    GP1 = 0x05000000;
    upload(FONT_X, FONT_Y, FONT_TEX_W, FONT_TEX_H, font_tex);
    upload(CLUT_X, CLUT_Y, 16, 2, clut);    /* 16 entries (+ a padding row) */
    back = 1;
    frame_count = 0;
    /* clear both buffers, then show */
    GP0 = 0x02000000;
    GP0 = 0;
    GP0 = (480 << 16) | 320;
    gpu_wait();
    GP1 = 0x03000000;                       /* display on */
    T1_MODE = 0x0100;                       /* root counter 1 counts hblanks: frame timing in lines */
}

/* GP1(10h) index 7: the GPU version (2 on the 208-pin GPU); the old 160-pin GPU does not answer
   index 7, so GPUREAD keeps the previous answer: returns 0 for it */
int gpu_version(void)
{
    u32 a, b;

    gpu_wait();
    GP1 = 0x10000004;                       /* drawing area bottom-right: a known nonzero answer */
    a = GP0;
    GP1 = 0x10000007;
    b = GP0;
    return a == b ? 0 : (int)(b & 0xFFFFFF);
}

u32 *prim(int words)
{
    u32 *p = pk;

    if (pk + words + 1 >= pk_end)
        return 0;
    *p = (u32)words << 24 | 0x00FFFFFF;
    if (pk_last)
        *pk_last = (*pk_last & 0xFF000000) | ((u32)p & 0x00FFFFFF);
    pk_last = p;
    pk += words + 1;
    return p + 1;
}

int prim_used(void)                     /* words of the list this frame so far, to size PK_WORDS by */
{
    return (int)(pk - pk_base);
}

u32 *prim_open(int words)
{
    return pk + words < pk_end ? pk : 0;
}

void prim_close(u32 *first, u32 *last, u32 *end)
{
    if (!last)
        return;
    *last |= 0x00FFFFFF;
    if (pk_last)
        *pk_last = (*pk_last & 0xFF000000) | ((u32)first & 0x00FFFFFF);
    pk_last = last;
    pk = end;
}

static u32 dummy[16];
#define PRIM(n) (prim(n) ? pk_last + 1 : dummy)

void ot_clear(u32 *ot, int n)
{
    DPCR |= 0x08000000;                     /* DMA channel 6 (OTC) on */
    D6_MADR = (u32)&ot[n - 1];
    D6_BCR = n;
    D6_CHCR = 0x11000002;                   /* start, backwards: ot[i] -> &ot[i-1], ot[0] = end marker */
    while (D6_CHCR & 0x01000000)
        ;
}

u32 *prim_ot(u32 *ot, int z, int words)
{
    u32 *p = pk;

    if (pk + words + 1 >= pk_end)
        return dummy;
    *p = (u32)words << 24 | (ot[z] & 0x00FFFFFF);
    ot[z] = (ot[z] & 0xFF000000) | ((u32)p & 0x00FFFFFF);
    pk += words + 1;
    return p + 1;
}

void ot_draw(u32 *ot, int n)
{
    if (pk_last)
        *pk_last = (*pk_last & 0xFF000000) | ((u32)&ot[n - 1] & 0x00FFFFFF);
    pk_last = &ot[0];                       /* the table ends at ot[0]: the next prim() links from there */
}

static int clear_x, clear_y, clear_w = 320, clear_h = 240;

/* the part of the screen frame_begin clears; the rest keeps what the last frame drawn to that buffer left
   there (x and w are rounded to 16, as the fill command does) */
void frame_clear_area(int x, int y, int w, int h)
{
    clear_x = x, clear_y = y, clear_w = w, clear_h = h;
}

void frame_begin(u32 clear)
{
    u32 *p;
    int y = back ? 240 : 0;

    t_begin = T1_CNT;
    if (pipelined) {
        pk_base = pk_buf + half * (PK_WORDS / 2);
        pk_end = pk_base + PK_WORDS / 2;
    }
    pk = pk_base;
    pk_last = 0;
    p = PRIM(6);
    p[0] = 0xE1000000 | 1 << 9 | 1 << 10 | TPAGE(0);   /* dither, draw to the displayed area allowed */
    p[1] = 0xE3000000 | y << 10;                        /* drawing area */
    p[2] = 0xE4000000 | (y + 239) << 10 | 319;
    p[3] = 0xE5000000 | y << 11;                        /* offset */
    p[4] = 0xE6000000;
    p[5] = 0;                                           /* NOP */
    p = PRIM(3);
    p[0] = 0x02000000 | clear;
    p[1] = (y + clear_y) << 16 | clear_x;
    p[2] = clear_h << 16 | clear_w;
}

void gpu_frame_interval(int n)
{
    interval = n < 1 ? 1 : n;
}

/* wait for the VSync that shows the next frame: with an interval of n, the first one after n - 1 frames'
   worth of scanlines since the last flip (so a frame that overran by a little still waits for a fresh
   one, and the pace stays even) */
static void vsync_paced(void)
{
    if (interval > 1) {
        while (((T1_CNT - t_flip) & 0xFFFF) < (u32)(interval - 1) * 263 + 20)
            if (gpu_idle)
                gpu_idle();
        I_STAT = ~1;                        /* a VBlank seen during the work does not count */
    }
    vsync();
}

void gpu_pipeline(int on)
{
    gpu_wait();
    pipelined = on;
    half = 0;
    pk_base = pk_buf;
    pk_end = pk_buf + PK_WORDS;
}

/* pipelined: wait for the GPU to finish the previous frame's list, show that frame at VSync, then start
   this one's list and return while the GPU draws it */
static void frame_end_pipelined(void)
{
    u32 t0, t1;

    t0 = T1_CNT;
    frame_cpu_lines = (t0 - t_begin) & 0xFFFF;
    gpu_wait();
    frame_gpu_lines = (T1_CNT - t0) & 0xFFFF;   /* here: how long the CPU waited for the GPU */
    flush_later();
    vsync_paced();
    GP1 = 0x05000000 | (back ? 0 : 240) << 10;  /* the frame the GPU just finished */
    t1 = T1_CNT;
    frame_flip_lines = (t1 - t_flip) & 0xFFFF;
    t_flip = t1;
    D2_MADR = (u32)pk_base;
    D2_BCR = 0;
    D2_CHCR = 0x01000401;
    back ^= 1;
    half ^= 1;
    frame_count++;
}

void frame_end(void)
{
    u32 t0;

    if (pipelined) {
        frame_end_pipelined();
        return;
    }
    gpu_wait();
    flush_later();
    t0 = T1_CNT;
    frame_cpu_lines = (t0 - t_begin) & 0xFFFF;
    D2_MADR = (u32)pk_base;
    D2_BCR = 0;
    D2_CHCR = 0x01000401;                   /* to the GPU, linked list, start */
    gpu_wait();
    frame_gpu_lines = (T1_CNT - t0) & 0xFFFF;
    vsync_paced();
    GP1 = 0x05000000 | (back ? 240 : 0) << 10;
    frame_flip_lines = (T1_CNT - t_flip) & 0xFFFF;
    t_flip = T1_CNT;
    back ^= 1;
    frame_count++;
}

void blend_mode(int mode)
{
    u32 *p = PRIM(1);
    p[0] = 0xE1000000 | 1 << 9 | 1 << 10 | TPAGE(mode < 0 ? 0 : mode);
}

void sprite4(int x, int y, int w, int h, int vram_x, int vram_y, int clut_x, int clut_y)
{
    u32 *p = PRIM(5);
    p[0] = 0xE1000000 | 1 << 9 | 1 << 10 | (vram_x / 64) | (vram_y / 256) << 4;   /* 4bpp page */
    p[1] = 0x65000000;                                  /* textured rectangle, raw texture */
    p[2] = (u32)y << 16 | (x & 0xFFFF);
    p[3] = (u32)((clut_x / 16) | clut_y << 6) << 16 | (vram_y & 255) << 8;
    p[4] = (u32)h << 16 | w;
}

#define XY(x, y) ((u32)((y) & 0xFFFF) << 16 | ((x) & 0xFFFF))
#define SEMI(b) ((b) >= 0 ? 0x02000000 : 0)

void quad_grad(int x0, int y0, int x1, int y1, u32 c0, u32 c1, u32 c2, u32 c3, int blend)
{
    u32 *p;

    if (blend >= 0)
        blend_mode(blend);
    p = PRIM(8);
    p[0] = 0x38000000 | SEMI(blend) | c0;
    p[1] = XY(x0, y0);
    p[2] = c1;
    p[3] = XY(x1, y0);
    p[4] = c2;
    p[5] = XY(x0, y1);
    p[6] = c3;
    p[7] = XY(x1, y1);
}

void rect(int x, int y, int w, int h, u32 c, int blend)
{
    quad_grad(x, y, x + w, y + h, c, c, c, c, blend);
}

void rect_vgrad(int x, int y, int w, int h, u32 top, u32 bottom, int blend)
{
    quad_grad(x, y, x + w, y + h, top, top, bottom, bottom, blend);
}

void rect_hgrad(int x, int y, int w, int h, u32 left, u32 right, int blend)
{
    quad_grad(x, y, x + w, y + h, left, right, left, right, blend);
}

/* textured Gouraud quad from glyph ch: xy = 4 corners (TL, TR, BL, BR), colours top and bottom */
static void tquad(int ch, int *xy, u32 top, u32 bottom, int blend, int uw, int vh)
{
    u32 *p;
    int g = (ch & 0xFF) - 0x20;
    int u = (g & 15) * FONT_CELL, v = (g >> 4) * FONT_CELL;

    p = PRIM(12);
    p[0] = 0x3C000000 | SEMI(blend) | top;
    p[1] = XY(xy[0], xy[1]);
    p[2] = CLUT << 16 | v << 8 | u;
    p[3] = top;
    p[4] = XY(xy[2], xy[3]);
    p[5] = (u32)TPAGE(blend < 0 ? 0 : blend) << 16 | v << 8 | (u + uw);
    p[6] = bottom;
    p[7] = XY(xy[4], xy[5]);
    p[8] = (v + vh) << 8 | u;
    p[9] = bottom;
    p[10] = XY(xy[6], xy[7]);
    p[11] = (v + vh) << 8 | (u + uw);
}

static int glyph_w(int c)
{
    c &= 0xFF;
    if (c < 0x20 || c >= 0xA0)
        return 0;
    return font_width[c - 0x20];
}

int char_width(int c, int scale)
{
    return (glyph_w(c) + 1) * scale;
}

/* clip drawing to a screen rectangle (within this frame's buffer) */
void clip_rect(int x, int y, int w, int h)
{
    u32 *p = PRIM(2);
    int oy = back ? 240 : 0;

    p[0] = 0xE3000000 | (u32)(y + oy) << 10 | x;
    p[1] = 0xE4000000 | (u32)(y + oy + h - 1) << 10 | (x + w - 1);
}

void clip_reset(void)
{
    clip_rect(0, 0, SCREEN_W, SCREEN_H);
}

int text_width(char *s, int scale)
{
    int w = 0;
    u8 *q = (u8 *)s;

    for (; *q; q++)
        w += (glyph_w(*q) + 1) * scale;
    return w ? w - scale : 0;
}

int text_wave(int x, int y, char *s, int scale, u32 top, u32 bottom, int blend, int amp, int phase)
{
    u8 *q = (u8 *)s;
    int x0 = x, i = 0, w, dy, xy[8];

    for (; *q; q++, i++) {
        w = glyph_w(*q);
        if (*q != ' ' && w) {
            dy = amp ? (isin(phase + i * 20) * amp) >> 12 : 0;
            xy[0] = x;             xy[1] = y + dy;
            xy[2] = x + w * scale; xy[3] = y + dy;
            xy[4] = x;             xy[5] = y + dy + FONT_GLYPH_H * scale;
            xy[6] = x + w * scale; xy[7] = y + dy + FONT_GLYPH_H * scale;
            tquad(*q, xy, top, bottom, blend, w, FONT_GLYPH_H);
        }
        x += (w + 1) * scale;
    }
    return x - x0 - scale;
}

int text(int x, int y, char *s, int scale, u32 top, u32 bottom, int blend)
{
    return text_wave(x, y, s, scale, top, bottom, blend, 0, 0);
}

void text_outline(int x, int y, char *s, int scale, u32 top, u32 bottom, u32 edge, int amp, int phase)
{
    int o = scale > 2 ? 2 : 1;

    text_wave(x - o, y, s, scale, edge, edge, BLEND_NONE, amp, phase);
    text_wave(x + o, y, s, scale, edge, edge, BLEND_NONE, amp, phase);
    text_wave(x, y - o, s, scale, edge, edge, BLEND_NONE, amp, phase);
    text_wave(x, y + o + o, s, scale, edge, edge, BLEND_NONE, amp, phase);    /* deeper drop below */
    text_wave(x, y, s, scale, top, bottom, BLEND_NONE, amp, phase);
}

void glyph_quad(int ch, int *xy, u32 c, int blend)
{
    tquad(ch, xy, c, c, blend, glyph_w(ch), FONT_GLYPH_H);
}

int isin(int a)
{
    return sintab[a & 255];
}

int icos(int a)
{
    return sintab[(a + 64) & 255];
}

u32 rnd(void)
{
    static u32 seed = 0x9C1A0009;
    seed = seed * 1103515245 + 12345;
    return seed >> 8;
}

u32 lerp_rgb(u32 a, u32 b, int t)
{
    int k, out = 0, ca, cb;

    for (k = 0; k < 24; k += 8) {
        ca = (a >> k) & 0xFF;
        cb = (b >> k) & 0xFF;
        out |= ((ca + (((cb - ca) * t) >> 8)) & 0xFF) << k;
    }
    return out;
}

void tri(int x0, int y0, int x1, int y1, int x2, int y2, u32 c, int blend)
{
    u32 *p;

    if (blend >= 0)
        blend_mode(blend);
    p = PRIM(4);
    p[0] = 0x20000000 | SEMI(blend) | c;
    p[1] = XY(x0, y0);
    p[2] = XY(x1, y1);
    p[3] = XY(x2, y2);
}

void tri_grad(int x0, int y0, int x1, int y1, int x2, int y2, u32 c0, u32 c1, u32 c2, int blend)
{
    u32 *p;

    if (blend >= 0)
        blend_mode(blend);
    p = PRIM(6);
    p[0] = 0x30000000 | SEMI(blend) | c0;
    p[1] = XY(x0, y0);
    p[2] = c1;
    p[3] = XY(x1, y1);
    p[4] = c2;
    p[5] = XY(x2, y2);
}

/* a filled ellipse as a triangle fan, centre colour c (gouraud out to edge colour e) */
void ellipse(int cx, int cy, int rx, int ry, u32 c, u32 e, int blend)
{
    int i, a0, a1, segs = rx + ry > 24 ? 16 : rx + ry > 8 ? 12 : 8;
    u32 *p;

    if (blend >= 0)
        blend_mode(blend);
    for (i = 0; i < segs; i++) {
        a0 = i * 256 / segs;
        a1 = (i + 1) * 256 / segs;
        p = PRIM(6);
        if (!p)
            return;
        p[0] = 0x30000000 | SEMI(blend) | c;
        p[1] = XY(cx, cy);
        p[2] = e;
        p[3] = XY(cx + icos(a0) * rx / 4096, cy + isin(a0) * ry / 4096);
        p[4] = e;
        p[5] = XY(cx + icos(a1) * rx / 4096, cy + isin(a1) * ry / 4096);
    }
}
