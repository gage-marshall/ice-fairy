/*
 * Read the License: sector 4 of this very disc, read with the polled CD driver and shown in a
 * scrolling panel. The text is wrapped to the panel at load time (its lines are ~100 characters,
 * the panel fits ~45), headings and the opening joke are tinted, and scrolling eases.
 */
#include "gpu.h"
#include "pad.h"
#include "cd.h"

extern int printf(char *fmt, ...);
extern void backdrop(void);

#define MAXL     240
#define LW       72
#define LH       11                 /* line height */
#define PX       14                 /* panel */
#define PY       32
#define PW       292
#define PH       184
#define TEXT_X   (PX + 10)
#define TEXT_W   (PW - 26)
#define VIS      ((PH - 8) / LH)

static char lines[MAXL][LW];
static u8 kind[MAXL];               /* 0 body, 1 heading, 2 the opening joke */
static int nl, nbytes;
static u32 sec[512];

static void emit(char *t, int a, int b, int first, int para)
{
    int n = b - a, i;

    if (nl >= MAXL)
        return;
    if (n > LW - 1)
        n = LW - 1;
    for (i = 0; i < n; i++)
        lines[nl][i] = t[a + i];
    lines[nl][n] = 0;
    if (para == 0)
        kind[nl] = 2;                   /* "Licensed by ... is a phrase you will not find ..." */
    else if (first && n > 0 && n < 34 && t[b - 1] != '.' && t[b - 1] != ':' && t[b - 1] != ',')
        kind[nl] = 1;
    else
        kind[nl] = 0;
    nl++;
}

/* undo the file's own hard wrapping: a line of 60+ characters followed by a non-blank line
   continues into it; runs of spaces collapse (Sony's string pads with them) */
static char flow[2304];

static int reflow(char *t, int n)
{
    int i = 0, o = 0, a, b, len, k;

    while (i < n && o < (int)sizeof flow - 2) {
        a = i;
        while (i < n && t[i] != '\n')
            i++;
        b = i;                          /* line is t[a..b) */
        len = b - a;
        while (a < b && t[a] == ' ')
            a++;
        for (k = a; k < b && o < (int)sizeof flow - 2; k++)
            if (!(t[k] == ' ' && o > 0 && flow[o - 1] == ' '))
                flow[o++] = t[k];
        if (i < n) {
            i++;                        /* past the newline */
            if (len >= 60 && i < n && t[i] != '\n') {
                if (o > 0 && flow[o - 1] != ' ')
                    flow[o++] = ' ';
            } else
                flow[o++] = '\n';
        }
    }
    flow[o] = 0;
    return o;
}

/* greedy wrap at TEXT_W pixels, breaking at the last space; spacing inside lines is kept */
static void wrap(char *t, int n)
{
    int i = 0, start, w, last_sp, first, para = 0, cw;

    nl = 0;
    while (i < n) {
        start = i;
        w = 0;
        last_sp = -1;
        first = 1;
        while (i < n && t[i] != '\n') {
            cw = char_width(t[i], 1);
            if (w + cw > TEXT_W && i > start) {
                if (last_sp > start) {
                    emit(t, start, last_sp, first, para);
                    i = last_sp + 1;
                } else
                    emit(t, start, i, first, para);
                first = 0;
                start = i;
                w = 0;
                last_sp = -1;
                continue;
            }
            if (t[i] == ' ')
                last_sp = i;
            w += cw;
            i++;
        }
        emit(t, start, i, first, para);
        if (start == i && first)        /* a blank line ends a paragraph */
            para++;
        i++;
    }
}

static void frame_ui(int sy, char *status)
{
    int i, y, first, thumb_h, thumb_y, track = PH - 8, max;
    char *title = "Read the License";
    u32 top, bot;

    frame_begin(0);
    backdrop();
    text_outline((SCREEN_W - text_width(title, 2)) / 2, 8, title, 2,
                 RGB(255, 255, 255), RGB(150, 230, 255), RGB(4, 8, 28), 0, 0);

    rect_vgrad(PX, PY, PW, PH, RGB(6, 14, 38), RGB(3, 8, 24), BLEND_NONE);
    rect(PX, PY, PW, 1, RGB(120, 200, 255), BLEND_NONE);
    rect(PX, PY + PH - 1, PW, 1, RGB(60, 110, 170), BLEND_NONE);

    clip_rect(PX + 1, PY + 2, PW - 2, PH - 4);
    first = sy / LH - 1;
    if (first < 0)
        first = 0;
    for (i = first; i < nl && i < first + VIS + 3; i++) {
        y = PY + 5 + i * LH - sy;
        if (kind[i] == 1) {
            top = RGB(255, 255, 255);
            bot = RGB(140, 220, 255);
        } else if (kind[i] == 2) {
            top = RGB(255, 225, 150);
            bot = RGB(230, 160, 80);
        } else {
            top = RGB(200, 218, 240);
            bot = RGB(150, 175, 215);
        }
        text(TEXT_X, y, lines[i], 1, top, bot, BLEND_NONE);
    }
    /* soft edges where lines scroll in and out */
    rect_vgrad(PX + 1, PY + 1, PW - 2, 8, RGB(30, 30, 30), RGB(0, 0, 0), BLEND_SUB);
    rect_vgrad(PX + 1, PY + PH - 9, PW - 2, 8, RGB(0, 0, 0), RGB(30, 30, 30), BLEND_SUB);
    clip_reset();

    /* scrollbar */
    max = (nl - VIS) * LH;
    rect(PX + PW - 8, PY + 4, 2, track, RGB(20, 40, 70), BLEND_NONE);
    if (max > 0) {
        thumb_h = track * VIS / nl;
        if (thumb_h < 10)
            thumb_h = 10;
        thumb_y = PY + 4 + (track - thumb_h) * sy / max;
        rect(PX + PW - 9, thumb_y, 4, thumb_h, RGB(120, 200, 255), BLEND_NONE);
    }

    rect(0, 222, SCREEN_W, 18, RGB(0, 4, 16), BLEND_HALF);
    text(12, 226, "\204 Scroll   L1/R1 Page   \202 Back", 1, RGB(150, 180, 220), RGB(110, 140, 190), BLEND_NONE);
    text(SCREEN_W - 12 - text_width(status, 1), 226, status, 1, RGB(150, 180, 220), RGB(110, 140, 190),
         BLEND_NONE);
    frame_end();
}

static void itoa_into(char *dst, char *prefix, int v, char *suffix)
{
    char tmp[12];
    int n = 0;

    while (*prefix)
        *dst++ = *prefix++;
    do {
        tmp[n++] = '0' + v % 10;
        v /= 10;
    } while (v);
    while (n)
        *dst++ = tmp[--n];
    while (*suffix)
        *dst++ = *suffix++;
    *dst = 0;
}

void license(void)
{
    static char status[32];
    char *t = (char *)sec;
    int ty = 0, sy16 = 0, max, i;

    nl = 0;
    frame_ui(0, "reading sector 4...");
    if (cd_read(4, 1, sec)) {
        printf("license: sector 4 read failed\n");
        lines[0][0] = 0;
        nl = 0;
        for (i = 0; i < 90 && !(pad_pressed & (PAD_CIRCLE | PAD_CROSS)); i++) {
            pad_poll();
            frame_ui(0, "could not read sector 4");
        }
        return;
    }
    for (nbytes = 0; nbytes < 2048 && t[nbytes]; nbytes++)
        ;
    wrap(flow, reflow(t, nbytes));
    itoa_into(status, "sector 4, ", nbytes, " bytes");
    printf("license: %d bytes, %d lines\n", nbytes, nl);
    max = (nl - VIS) * LH;
    if (max < 0)
        max = 0;

    for (;;) {
        pad_poll();
        if (pad_pressed & (PAD_CIRCLE | PAD_CROSS | PAD_START))
            break;
        if (pad_pressed & PAD_DOWN)
            ty += LH * 2;
        if (pad_pressed & PAD_UP)
            ty -= LH * 2;
        if (pad_pressed & (PAD_R1 | PAD_RIGHT))
            ty += LH * (VIS - 2);
        if (pad_pressed & (PAD_L1 | PAD_LEFT))
            ty -= LH * (VIS - 2);
        if (ty < 0)
            ty = 0;
        if (ty > max)
            ty = max;
        sy16 += (ty * 16 - sy16) / 4;
        if (sy16 - ty * 16 < 4 && ty * 16 - sy16 < 4)
            sy16 = ty * 16;
        frame_ui(sy16 / 16, status);
    }
}
