/*
 * Memory card save files, the way the BIOS and games lay them out: a one-block file (8 KB) with a
 * directory entry in block 0, a title frame (Shift-JIS title, icon CLUT), one icon frame (16x16
 * 4bpp, shown still), then the data.
 */
/* 0 ok, -1 no card, -2 no such save, -3 read error */
int save_load(int port, char *name, unsigned char *data, int len);
/* 0 ok, -1 no card, -2 card full, -3 write error. title: Shift-JIS, NUL-terminated, <= 64 bytes */
int save_store(int port, char *name, unsigned char *title, unsigned char *clut32, unsigned char *icon128,
               unsigned char *data, int len);
