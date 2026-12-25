/* System: the BIOS's printf, timing, and whether the board's monitor is there. */
extern int printf(char *fmt, ...);

#define HBLANKS()   (*(volatile u32 *)0x1F801110 & 0xFFFF)   /* root counter 1, set by gpu_init: +1 a
                                                                scanline, 15734 a second; wraps at 65536 */
int monitor_present(void);      /* run from the host: the monitor owns the exception vector */
