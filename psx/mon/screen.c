/*
 * The monitor's status screen: a few lines of plain text on the TV, so it is clear what the console is
 * doing (waiting for the host, loading, starting a program, booting a disc). Drawn only while the monitor
 * owns the machine, never under a running program, and in the lower half of the screen, so a program's
 * own output and the host's screenshots of it are left alone.
 *
 * 5x7 glyphs (gen/monfont.h, from the menu font) drawn double size as 2x2 GPU rectangles: 26 characters
 * per line. The kernel gap is tight, so the font holds only the characters of mon.c's scr_line() messages
 * (mkmonfont.py collects them): any other character prints as a space.
 */
#include "monfont.h"

#define GP0     (*(volatile unsigned long *)0xBF801810)
#define GP1     (*(volatile unsigned long *)0xBF801814)
#define GPUSTAT (*(volatile unsigned long *)0xBF801814)

#define BG      0x401000                /* dark blue, as in the demo (GPU colours are 0xBBGGRR) */
#define FG      0xFFFFFF
#define TOP     120                     /* first line's y: the upper half belongs to programs */
#define LINE_H  20
#define LEFT    16
#define ADV     12                      /* 5 columns x 2, plus 2 pixels of space */

/* A command word: wait until the GPU takes one. Not for parameters: bit 26 stays clear while it is still
   receiving a command's parameters, so waiting for it before each of those never ends. They go straight
   into the 16-word FIFO instead. */
static void gp0(unsigned long w)
{
    while (!(GPUSTAT & 0x04000000))
        ;
    GP0 = w;
}

static void fill(unsigned long bgr, unsigned long x, unsigned long y, unsigned long w, unsigned long h)
{
    gp0(0x02000000 | bgr);
    GP0 = y << 16 | x;
    GP0 = h << 16 | w;
}

/* Display on (320x240 NTSC, 15-bit, from VRAM 0,0), drawing to the whole screen, cleared. */
void scr_init(void)
{
    GP1 = 0x00000000;                   /* reset */
    GP1 = 0x08000001;                   /* 320 wide, 240 lines, NTSC, 15-bit */
    GP1 = 0x06000000 | (0xC60 << 12) | 0x260;
    GP1 = 0x07000000 | (0x100 << 10) | 0x010;
    GP1 = 0x05000000;                   /* display from VRAM (0,0) */
    gp0(0xE1000400);                    /* draw mode: drawing to the displayed area allowed */
    gp0(0xE3000000);                    /* drawing area 0,0 .. 319,239 */
    gp0(0xE4000000 | 239 << 10 | 319);
    gp0(0xE5000000);                    /* no offset */
    fill(BG, 0, 0, 320, 240);
    GP1 = 0x03000000;                   /* display enable */
}

/* Replace line `row` (0-5) with s. */
void scr_line(int row, char *s)
{
    unsigned long x = LEFT, y = TOP + row * LINE_H, bits;
    int c, g, r, i;

    fill(BG, 0, y, 320, LINE_H);
    for (; *s && x < 320 - ADV; s++, x += ADV) {
        c = *s;
        for (g = 0; MONFONT_CHARS[g] && MONFONT_CHARS[g] != c; g++)
            ;
        if (!MONFONT_CHARS[g])
            continue;                   /* space, or no glyph */
        for (r = 0; r < 7; r++)
            for (bits = monfont[g][r], i = 0; i < 5; i++)
                if (bits & (0x10 >> i)) {
                    gp0(0x60000000 | FG);           /* rectangle, variable size, flat */
                    GP0 = (y + 2 * r) << 16 | (x + 2 * i);
                    GP0 = 2 << 16 | 2;
                }
    }
}
