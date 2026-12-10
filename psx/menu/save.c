/* Memory card save files (save.h), over pad.c's frame reads and writes. */
#include "pad.h"
#include "save.h"

static unsigned char fr[128];

static void zero(unsigned char *p, int n) { while (n--) *p++ = 0; }
static void copy(unsigned char *d, unsigned char *s, int n) { while (n--) *d++ = *s++; }

static int name_is(unsigned char *e, char *name)
{
    int i;
    for (i = 0; name[i]; i++)
        if (e[10 + i] != (unsigned char)name[i])
            return 0;
    return e[10 + i] == 0;
}

/* the directory entry (1..15) holding `name`, or with want_free the first free one; 0 none, <0 error */
static int find(int port, char *name, int want_free)
{
    int b, r;

    for (b = 1; b < 16; b++) {
        if ((r = mc_read(port, b, fr)) < 0)
            return r == -1 ? -1 : -3;
        if (want_free ? (fr[0] & 0xF0) == 0xA0 : fr[0] == 0x51 && name_is(fr, name))
            return b;
    }
    return 0;
}

int save_load(int port, char *name, unsigned char *data, int len)
{
    int b = find(port, name, 0), i, n;

    if (b <= 0)
        return b == 0 ? -2 : b;
    for (i = 0; i * 128 < len; i++) {
        if (mc_read(port, b * 64 + 2 + i, fr) < 0)
            return -3;
        n = len - i * 128 > 128 ? 128 : len - i * 128;
        copy(data + i * 128, fr, n);
    }
    return 0;
}

int save_store(int port, char *name, unsigned char *title, unsigned char *clut32, unsigned char *icon128,
               unsigned char *data, int len)
{
    int b = find(port, name, 0), i, n, chk;

    if (b == 0)
        b = find(port, name, 1);
    if (b <= 0)
        return b == 0 ? -2 : b;
    zero(fr, 128);                                  /* title frame */
    fr[0] = 'S';
    fr[1] = 'C';
    fr[2] = 0x11;                                   /* icon: one frame, still */
    fr[3] = 1;                                      /* blocks */
    for (i = 0; i < 64 && (title[i] || title[i + 1]); i++)
        fr[4 + i] = title[i];
    copy(fr + 0x60, clut32, 32);
    if (mc_write(port, b * 64, fr) < 0)
        return -3;
    copy(fr, icon128, 128);
    if (mc_write(port, b * 64 + 1, fr) < 0)
        return -3;
    for (i = 0; i * 128 < len; i++) {
        zero(fr, 128);
        n = len - i * 128 > 128 ? 128 : len - i * 128;
        copy(fr, data + i * 128, n);
        if (mc_write(port, b * 64 + 2 + i, fr) < 0)
            return -3;
    }
    zero(fr, 128);                                  /* the directory entry last: the file appears whole */
    fr[0] = 0x51;                                   /* in use, first (and only) block */
    fr[5] = 0x20;                                   /* 0x2000 bytes */
    fr[8] = fr[9] = 0xFF;                           /* no next block */
    for (i = 0; name[i] && i < 20; i++)
        fr[10 + i] = name[i];
    for (chk = 0, i = 0; i < 127; i++)
        chk ^= fr[i];
    fr[127] = chk;
    return mc_write(port, b, fr) < 0 ? -3 : 0;
}
