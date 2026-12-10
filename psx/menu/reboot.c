/*
 * Reboot: two ways back to the BIOS.
 *   Restart     a warm boot through the reset vector: the whole BIOS again, intro and logo included.
 *   BIOS menu   the BIOS's own shell (memory cards, CD player), with its first disc check patched out
 *               so it opens its menu even with this disc in the drive. Its CD poll then finds a licensed
 *               disc within moments and exits to boot it: with this disc still in, that is us again;
 *               open the lid and swap, and closing it boots the new disc, no power cycle. (Verified in
 *               Redux.) Every consumer BIOS from v1.0 to v4.5 has a row in shelltab.h, generated from
 *               the decompile (tools/disc/shelltab.py); v4.x shells are compressed in ROM, and
 *               bios_shell patches them through a hook once unpacked. An unknown ROM gets a message.
 * A jump to the reset vector does not reset the hardware the way the reset line does, so the CD is
 * paused, its interrupts acknowledged and the SPU silenced before the BIOS takes over.
 */
#include "gpu.h"
#include "pad.h"
#include "cd.h"

extern int printf(char *fmt, ...);
extern void backdrop(void);
extern void cpu_reset(void);
extern void irq_on(void);
extern void bios_shell(u32 *row);

#include "shelltab.h"

#define ROMW(a)  (*(volatile u32 *)(a))
#define J_SHELL  0x0800C000             /* j 0x80030000 */

/* this ROM's row: kernel date and version-area sum, then the patch site really in ROM */
static u32 *find_shell(void)
{
    u32 sum = 0, *r;
    int i;

    for (i = 0; i < 16; i++)
        sum += ROMW(0xBFC7FF30 + 4 * i);
    for (i = 0; i < N_SHELLS; i++) {
        r = shelltab[i];
        if (ROMW(0xBFC00100) != r[0] || sum != r[1])
            continue;
        if (r[6] ? ROMW(r[2] + r[6]) == J_SHELL : ROMW(r[2] + r[4]) == r[5])
            return r;
    }
    return 0;
}

#define I_STAT   (*(volatile u32 *)0x1F801070)
#define I_MASK   (*(volatile u32 *)0x1F801074)
#define CD_STAT  (*(volatile u8 *)0x1F801800)
#define CD_REG3  (*(volatile u8 *)0x1F801803)
#define SPU_MVOL_L (*(volatile u16 *)0x1F801D80)
#define SPU_MVOL_R (*(volatile u16 *)0x1F801D82)

#define PW 236
#define PH 112

static char *names[2] = { "Restart", "BIOS menu" };
static char *notes[2] = { "The intro again, from the top.", "Open the lid to swap discs." };

static void quiet(void)
{
    cd_stream_stop();                   /* Pause, plain 1x data mode */
    CD_STAT = 1;
    CD_REG3 = 0x1F;                     /* acknowledge anything pending */
    SPU_MVOL_L = 0;
    SPU_MVOL_R = 0;
    I_STAT = 0;
}

static void draw(int sel, int open, char *msg, int fade, u32 fade_col, int fade_blend)
{
    int x = (SCREEN_W - PW) / 2, y0 = (SCREEN_H - PH) / 2, h = PH * open / 8, y = y0 + (PH - h) / 2, i, ty;
    char *t = "Reboot";

    frame_begin(0);
    backdrop();
    rect(0, 0, SCREEN_W, SCREEN_H, RGB(24, 24, 24), BLEND_SUB);
    rect_vgrad(x, y, PW, h, RGB(10, 24, 60), RGB(4, 10, 30), BLEND_NONE);
    rect(x, y, PW, 1, RGB(120, 200, 255), BLEND_NONE);
    rect(x, y + h - 1, PW, 1, RGB(60, 110, 170), BLEND_NONE);
    rect(x, y, 1, h, RGB(90, 160, 220), BLEND_NONE);
    rect(x + PW - 1, y, 1, h, RGB(90, 160, 220), BLEND_NONE);
    if (open >= 8) {
        text_outline(x + (PW - text_width(t, 2)) / 2, y + 8, t, 2, RGB(255, 255, 255), RGB(150, 230, 255),
                     RGB(4, 8, 28), 0, 0);
        for (i = 0; i < 2; i++) {
            ty = y + 36 + i * 26;
            if (i == sel) {
                rect_hgrad(x + 10, ty - 2, PW - 20, 24, RGB(40, 110, 200), RGB(10, 30, 70), BLEND_NONE);
                text(x + 16, ty, "\205", 1, RGB(255, 255, 255), RGB(180, 230, 255), BLEND_NONE);
            }
            text(x + 30, ty, names[i], 1, i == sel ? RGB(255, 255, 255) : RGB(170, 195, 230),
                 i == sel ? RGB(190, 230, 255) : RGB(120, 150, 200), BLEND_NONE);
            text(x + 30, ty + 10, notes[i], 1, RGB(120, 150, 190), RGB(90, 115, 160), BLEND_NONE);
        }
        if (msg)
            text(x + (PW - text_width(msg, 1)) / 2, y + PH - 16, msg, 1, RGB(255, 200, 120),
                 RGB(230, 140, 70), BLEND_NONE);
        else
            text(x + (PW - text_width("\201 Go   \202 Back", 1)) / 2, y + PH - 16, "\201 Go   \202 Back", 1,
                 RGB(150, 180, 220), RGB(110, 140, 190), BLEND_NONE);
    }
    if (fade > 0)
        rect(0, 0, SCREEN_W, SCREEN_H, RGB(fade, fade, fade), fade_blend);
    if (fade >= 120 && fade_blend == BLEND_ADD)
        text_outline((SCREEN_W - text_width("brb", 3)) / 2, 100, "brb", 3, RGB(40, 60, 120), RGB(20, 30, 80),
                     fade_col, 0, 0);
    frame_end();
}

void reboot(void)
{
    int sel = 0, open = 0, f, msg_t = 0, test_t = 0;
    char *msg = 0;
    u32 *row;

    for (;;) {
        pad_poll();
        if (open < 8)
            open++;
        if (msg_t && !--msg_t)
            msg = 0;
#ifdef REBOOT_TEST
        if (open == 8 && ++test_t == 60) {      /* test builds: pick option REBOOT_TEST by itself */
            sel = REBOOT_TEST;
            pad_pressed |= PAD_CROSS;
        }
#endif
        if (pad_pressed & (PAD_CIRCLE | PAD_START))
            return;
        if (pad_pressed & (PAD_UP | PAD_DOWN))
            sel ^= 1;
        if ((pad_pressed & PAD_CROSS) && open >= 8) {
            if (sel == 0) {
                printf("reboot: restart through the reset vector\n");
                for (f = 0; f <= 255; f += 8)               /* to white */
                    draw(sel, 8, 0, f, RGB(255, 255, 255), BLEND_ADD);
                for (f = 0; f < 30; f++)
                    draw(sel, 8, 0, 255, RGB(255, 255, 255), BLEND_ADD);
                quiet();
                cpu_reset();
            }
            row = find_shell();
            if (!row) {
                printf("reboot: unknown BIOS (kernel date %x), not opening its shell\n", (int)ROMW(0xBFC00100));
                msg = "Not a BIOS I know. Restart works.";
                msg_t = 180;
                continue;
            }
            printf("reboot: BIOS menu (shell from %x, %s, interrupt mask %x handed back)\n", (int)row[2],
                   row[6] ? "packed" : "plain", (int)boot_imask);
            for (f = 0; f <= 255; f += 8)                   /* to black */
                draw(sel, 8, 0, f, 0, BLEND_SUB);
            quiet();
            I_MASK = boot_imask;
            irq_on();
            bios_shell(row);
            cpu_reset();                /* the shell found a licensed disc: boot it */
        }
        draw(sel, open, msg, 0, 0, BLEND_NONE);
    }
}
