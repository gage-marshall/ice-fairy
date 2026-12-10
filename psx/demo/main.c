/*
 * demo: something to watch. Turns the display on (320x240 NTSC, 15-bit), draws the three test squares and
 * bounces a white square across the screen, printing a frame count over the pipe every second.
 * Halt it from the host and the square freezes; continue and it moves again.
 */
extern int printf(char *fmt, ...);

#define GP0     (*(volatile unsigned long *)0x1F801810)
#define GP1     (*(volatile unsigned long *)0x1F801814)
#define GPUSTAT (*(volatile unsigned long *)0x1F801814)

volatile unsigned long frame;               /* peek me: 0x80010000 + its offset (see the map) */

static void fill(unsigned long bgr, int x, int y, int w, int h)
{
    while (!(GPUSTAT & 0x04000000))
        ;
    GP0 = 0x02000000 | bgr;
    GP0 = (y << 16) | x;
    GP0 = (h << 16) | w;
}

static void display_on(void)
{
    GP1 = 0x00000000;                       /* reset the GPU */
    GP1 = 0x08000001;                       /* 320 wide, 240 lines, NTSC, 15-bit */
    GP1 = 0x06000000 | (0xC60 << 12) | 0x260;   /* horizontal display range */
    GP1 = 0x07000000 | (0x100 << 10) | 0x010;   /* vertical display range */
    GP1 = 0x05000000;                       /* display starts at VRAM (0,0) */
    GP1 = 0x03000000;                       /* display enable */
}

static void wait_frame(void)
{
    volatile long i;
    for (i = 0; i < 90000; i++)             /* ~1/60 s of CPU time; good enough to watch */
        ;
}

int main(void)
{
    int x = 0, dx = 4, y = 120;

    display_on();
    fill(0x401000, 0, 0, 320, 240);         /* dark blue */
    fill(0x0000FF, 32, 32, 64, 64);         /* red */
    fill(0x00FF00, 128, 32, 64, 64);        /* green */
    fill(0xFF0000, 224, 32, 64, 64);        /* blue */
    printf("demo: display on, bouncing a square (halt me, then continue)\n");

    for (frame = 0;; frame++) {
        fill(0x401000, x, y, 32, 32);       /* erase */
        x += dx;
        if (x <= 0 || x >= 320 - 32)
            dx = -dx;
        fill(0xFFFFFF, x, y, 32, 32);       /* draw */
        if (frame % 60 == 0)
            printf("demo: frame %d\n", frame);
        wait_frame();
    }
}
