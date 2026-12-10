/*
 * Cirno's Perfect Boot Disc: the main menu.
 *
 * Icy gradient, falling snow, a huge slowly spinning (9), a wobbling title, a glowing selection bar
 * that glides between items, and a description line for the selected item. Items without a function
 * yet open a "not wired up" panel. Add a function to an item to wire it.
 */
#include "gpu.h"
#include "pad.h"

extern int printf(char *fmt, ...);
extern void badapple(void);
extern void license(void);
extern void report(void);
extern void bounce(void);
extern void reboot(void);
extern void frogs(void);
extern void mathclass(void);

/* ------------------------------------------------------------------------------- the items */
typedef struct {
    char *label;
    char *blurb;
    void (*run)(void);
} ITEM;

static ITEM items[] = {
    { "Bad Apple!!",         "Shadows on the wall, streamed from the disc.", badapple },
    { "Perfect Math Class",  "1 + 1 = \200. Show your work.",        mathclass },
    { "Freeze the Frogs",    "An ice fairy\047s favourite pastime.",          frogs },
    { "Bounce the Square",   "The demo that started it all.",              bounce },
    { "Read the License",    "Sector 4: the MIT license and credits.",     license },
    { "Console Report",      "What is this machine, actually?",            report },
    { "Reboot",              "Back to the BIOS, the strongest way.",       reboot },
};
#define N_ITEMS ((int)(sizeof items / sizeof items[0]))

/* --------------------------------------------------------------------------------- palette */
#define C_SKY_TOP    RGB(6, 10, 34)
#define C_SKY_BOT    RGB(28, 84, 150)
#define C_INK        RGB(4, 8, 28)
#define C_TITLE_TOP  RGB(255, 255, 255)
#define C_TITLE_BOT  RGB(110, 200, 255)
#define C_ITEM       RGB(120, 150, 196)
#define C_SEL_TOP    RGB(255, 255, 255)
#define C_SEL_BOT    RGB(150, 230, 255)
#define C_RIBBON     RGB(230, 40, 60)

/* ------------------------------------------------------------------------------------ snow */
#define N_FLAKES 44
static int fx[N_FLAKES], fy[N_FLAKES], fv[N_FLAKES], fp[N_FLAKES], fd[N_FLAKES];

static void snow_init(void)
{
    int i;
    for (i = 0; i < N_FLAKES; i++) {
        fx[i] = (rnd() % SCREEN_W) << 8;
        fy[i] = (rnd() % SCREEN_H) << 8;
        fd[i] = 1 + rnd() % 3;                  /* depth: 1 far .. 3 near */
        fv[i] = 60 + fd[i] * 50 + rnd() % 60;   /* fall speed, 1/256 px per frame */
        fp[i] = rnd() & 255;
    }
}

static void snow(void)
{
    int i, x, y, s, xy[8];
    u32 c;

    for (i = 0; i < N_FLAKES; i++) {
        fy[i] += fv[i];
        fx[i] += isin(fp[i] + frame_count) >> 5;
        if (fy[i] > (SCREEN_H + 16) << 8) {
            fy[i] = -16 << 8;
            fx[i] = (rnd() % SCREEN_W) << 8;
        }
        if (fx[i] < -16 << 8)
            fx[i] += (SCREEN_W + 32) << 8;
        if (fx[i] > (SCREEN_W + 16) << 8)
            fx[i] -= (SCREEN_W + 32) << 8;
        x = fx[i] >> 8;
        y = fy[i] >> 8;
        s = fd[i] == 3 ? 2 : 1;
        c = fd[i] == 1 ? RGB(40, 60, 90) : fd[i] == 2 ? RGB(80, 110, 150) : RGB(150, 190, 230);
        xy[0] = x;         xy[1] = y;
        xy[2] = x + 7 * s; xy[3] = y;
        xy[4] = x;         xy[5] = y + 7 * s;
        xy[6] = x + 7 * s; xy[7] = y + 7 * s;
        glyph_quad(0x83, xy, c, BLEND_ADD);
    }
}

/* the huge (9) turning slowly behind everything */
static void big_nine(void)
{
    int a = frame_count / 3, h = 78, cx = 252, cy = 150;
    int c = icos(a), s = isin(a), xy[8], k;
    static int dx[4] = { -1, 1, -1, 1 }, dy[4] = { -1, -1, 1, 1 };

    for (k = 0; k < 4; k++) {
        xy[2 * k] = cx + ((dx[k] * h * c - dy[k] * h * s) >> 12);
        xy[2 * k + 1] = cy + ((dx[k] * h * s + dy[k] * h * c) >> 12);
    }
    glyph_quad(0x80, xy, RGB(22, 40, 70), BLEND_ADD);
}

/* the sky, the (9) and the snow: shared with the other screens */
void backdrop(void)
{
    rect_vgrad(0, 0, SCREEN_W, SCREEN_H, C_SKY_TOP, C_SKY_BOT, BLEND_NONE);
    big_nine();
    snow();
}

/* ----------------------------------------------------------------------------------- title */
static void title(void)
{
    char *l1 = "Cirno\047s Perfect", *l2 = "BOOT DISC";
    int w1 = text_width(l1, 2), w2 = text_width(l2, 3);

    text_outline((SCREEN_W - w1) / 2, 10, l1, 2, RGB(170, 230, 255), RGB(90, 160, 230), C_INK, 0, 0);
    text_outline((SCREEN_W - w2) / 2, 32, l2, 3, C_TITLE_TOP, C_TITLE_BOT, C_INK, 2, frame_count * 3);
    /* a red ribbon of a divider, fading out to both sides */
    rect_hgrad(40, 68, 120, 2, RGB(0, 0, 0), C_RIBBON, BLEND_ADD);
    rect_hgrad(160, 68, 120, 2, C_RIBBON, RGB(0, 0, 0), BLEND_ADD);
}

/* ------------------------------------------------------------------------------------ menu */
#define MENU_Y   76
#define MENU_DY  18
#define MENU_X   64

static int sel, bar_y, slide[N_ITEMS], blurb_t;

static void menu(void)
{
    int i, y, target = (MENU_Y + sel * MENU_DY - 1) << 4, glow, bob;
    char *b;

    /* the bar glides toward the selection */
    bar_y += (target - bar_y) / 4;
    y = bar_y >> 4;
    glow = 150 + (isin(frame_count * 4) >> 7);         /* gentle pulse */
    rect_hgrad(36, y, 124, 19, RGB(0, 0, 0), RGB(glow / 4, glow / 2, glow * 3 / 4), BLEND_ADD);
    rect_hgrad(160, y, 124, 19, RGB(glow / 4, glow / 2, glow * 3 / 4), RGB(0, 0, 0), BLEND_ADD);
    rect_hgrad(36, y, 124, 1, RGB(0, 0, 0), RGB(120, 200, 255), BLEND_ADD);
    rect_hgrad(160, y, 124, 1, RGB(120, 200, 255), RGB(0, 0, 0), BLEND_ADD);
    rect_hgrad(36, y + 18, 124, 1, RGB(0, 0, 0), RGB(60, 110, 160), BLEND_ADD);
    rect_hgrad(160, y + 18, 124, 1, RGB(60, 110, 160), RGB(0, 0, 0), BLEND_ADD);

    for (i = 0; i < N_ITEMS; i++) {
        y = MENU_Y + i * MENU_DY;
        slide[i] += ((i == sel ? 160 : 0) - slide[i]) / 3;         /* 1/16 px: slide in 10 px */
        if (i == sel) {
            text(MENU_X + (slide[i] >> 4) + 1, y + 2, items[i].label, 2, C_INK, C_INK, BLEND_NONE);
            text(MENU_X + (slide[i] >> 4), y, items[i].label, 2, C_SEL_TOP, C_SEL_BOT, BLEND_NONE);
        } else
            text(MENU_X + (slide[i] >> 4), y, items[i].label, 2, C_ITEM, lerp_rgb(C_ITEM, C_INK, 80), BLEND_NONE);
    }
    /* cursor: a bobbing arrow on the bar */
    bob = isin(frame_count * 6) >> 11;
    text(MENU_X - 14 + bob, (bar_y >> 4) + 4, CH_CURSOR, 2, C_RIBBON, RGB(140, 10, 30), BLEND_NONE);

    /* the selected item's description, fading in */
    if (blurb_t < 256)
        blurb_t += 24;
    b = items[sel].blurb;
    text((SCREEN_W - text_width(b, 1)) / 2, 208, b, 1,
         lerp_rgb(C_SKY_BOT, RGB(200, 230, 255), blurb_t > 256 ? 256 : blurb_t),
         lerp_rgb(C_SKY_BOT, RGB(140, 190, 240), blurb_t > 256 ? 256 : blurb_t), BLEND_NONE);
}

static void footer(void)
{
    char *l = "\204 Select   \201 Confirm";
    char *r = "Ver. \200";

    rect(0, 222, SCREEN_W, 18, RGB(0, 4, 16), BLEND_HALF);
    text(12, 226, l, 1, RGB(150, 180, 220), RGB(110, 140, 190), BLEND_NONE);
    text(SCREEN_W - 12 - text_width(r, 1), 226, r, 1, RGB(150, 180, 220), RGB(110, 140, 190), BLEND_NONE);
    if (!pad_present)
        text(SCREEN_W / 2 - text_width("no controller", 1) / 2, 226, "no controller", 1,
             RGB(255, 120, 120), RGB(200, 60, 60), BLEND_NONE);
}

/* --------------------------------------------------------------------------- "not wired" panel */
static int panel_item = -1, panel_t;

static void panel(void)
{
    int w = 236, h = 84, x = (SCREEN_W - w) / 2, y0 = (SCREEN_H - h) / 2, hh, y;
    char *t = items[panel_item].label, *m1 = "Not wired up yet!", *m2 = "Cirno rates it \200 out of \200 anyway.";
    char *m3 = "\201 Back";

    if (panel_t < 8)
        panel_t++;
    hh = h * panel_t / 8;
    y = y0 + (h - hh) / 2;
    rect(0, 0, SCREEN_W, SCREEN_H, RGB(24, 24, 24), BLEND_SUB);          /* dim the menu */
    rect_vgrad(x, y, w, hh, RGB(10, 24, 60), RGB(4, 10, 30), BLEND_NONE);
    rect(x, y, w, 1, RGB(120, 200, 255), BLEND_NONE);
    rect(x, y + hh - 1, w, 1, RGB(60, 110, 170), BLEND_NONE);
    rect(x, y, 1, hh, RGB(90, 160, 220), BLEND_NONE);
    rect(x + w - 1, y, 1, hh, RGB(90, 160, 220), BLEND_NONE);
    if (panel_t < 8)
        return;
    text_outline(x + (w - text_width(t, 2)) / 2, y + 8, t, 2, C_SEL_TOP, C_SEL_BOT, C_INK, 0, 0);
    text(x + (w - text_width(m1, 1)) / 2, y + 36, m1, 1, RGB(255, 210, 120), RGB(230, 150, 70), BLEND_NONE);
    text(x + (w - text_width(m2, 1)) / 2, y + 50, m2, 1, RGB(200, 225, 255), RGB(150, 190, 240), BLEND_NONE);
    text(x + (w - text_width(m3, 1)) / 2, y + 68, m3, 1, RGB(150, 180, 220), RGB(110, 140, 190), BLEND_NONE);
}

/* ------------------------------------------------------------------------------------ main */
int main(void)
{
    int fade = 256;

    gpu_init();
    pad_init();
    snow_init();
    bar_y = (MENU_Y - 1) << 4;
    printf("Cirno\047s Perfect Boot Disc: menu up\n");
#ifdef AUTORUN
    sel = AUTORUN;                              /* test builds: open an item straight away */
    items[AUTORUN].run();
#endif

    for (;;) {
        pad_poll();
        if (panel_item >= 0) {
            if (pad_pressed & (PAD_CROSS | PAD_CIRCLE | PAD_START))
                panel_item = -1;
        } else {
            if (pad_pressed & PAD_UP) {
                sel = (sel + N_ITEMS - 1) % N_ITEMS;
                blurb_t = 0;
            }
            if (pad_pressed & PAD_DOWN) {
                sel = (sel + 1) % N_ITEMS;
                blurb_t = 0;
            }
            if (pad_pressed & (PAD_CROSS | PAD_START)) {
                printf("menu: %s\n", items[sel].label);
                if (items[sel].run)
                    items[sel].run();
                else {
                    panel_item = sel;
                    panel_t = 0;
                }
            }
        }

        frame_begin(C_SKY_TOP);
        backdrop();
        title();
        menu();
        footer();
        if (panel_item >= 0)
            panel();
        if (fade > 0) {                         /* fade in from black */
            rect(0, 0, SCREEN_W, SCREEN_H, RGB(fade > 255 ? 255 : fade, fade > 255 ? 255 : fade,
                                               fade > 255 ? 255 : fade), BLEND_SUB);
            fade -= 8;
        }
        frame_end();
    }
}
