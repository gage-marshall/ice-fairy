/*
 * hello: the monitor's end-to-end test program, built with newscc.
 *   1. BIOS printf (A(3Fh)) -> the monitor's putchar hook -> TTY
 *   2. a GPU fill: a 64x64 rectangle at (0,0) in VRAM, for screenshots
 *   3. a break instruction: the monitor stops, the host reads registers, then continues
 *   4. a deliberate bad store: the monitor reports the crash
 */
extern int printf(char *fmt, ...);

#define GP0     (*(volatile unsigned long *)0x1F801810)
#define GPUSTAT (*(volatile unsigned long *)0x1F801814)

static volatile long counter;

static void gpu_fill(unsigned long rgb, int x, int y, int w, int h)
{
    while (!(GPUSTAT & 0x04000000))
        ;
    GP0 = 0x02000000 | rgb;         /* fill rectangle (24-bit BGR) */
    GP0 = (y << 16) | x;
    GP0 = (h << 16) | w;
}

int main(void)
{
    int i;

    printf("hello from newscc: MIPS compilers 2.11 on a PlayStation\n");
    for (i = 0; i < 3; i++)
        printf("  line %d of %d\n", i + 1, 3);

    gpu_fill(0x0000FF, 0, 0, 64, 64);       /* red */
    gpu_fill(0x00FF00, 64, 0, 64, 64);      /* green */
    gpu_fill(0xFF0000, 128, 0, 64, 64);     /* blue */
    printf("filled three 64x64 squares at y=0\n");

    counter = 0x1234;
    asm_break();                            /* stop: host reads regs, continues */
    printf("continued after the break; counter = %x\n", counter);

    *(volatile long *)0x00000001 = 0;       /* unaligned store: address error, the monitor reports it */
    printf("not reached\n");
    return 0;
}
