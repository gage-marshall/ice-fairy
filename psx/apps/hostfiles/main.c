/*
 * hostfiles: exercises psx/sdk/host.h and times it (tools/psxapp.py run hostfiles). Writes, reads back,
 * appends, seeks and round-trips a 48 KB file under build/hostfs/hostfiles, printing PASS or FAIL for each.
 */
#include "psx.h"

#define BIG (48 * 1024)

static unsigned char big[BIG], back[BIG];
static int fails;

static void check(char *what, int ok)
{
    printf("%s %s\n", ok ? "PASS" : "FAIL", what);
    if (!ok)
        fails++;
}

static int ms(u32 t0)
{
    return (int)(((HBLANKS() - t0) & 0xFFFF) * 1000 / 15734);
}

int main(void)
{
    char buf[64], *msg = "hello from the console\n";
    int fd, n, i;
    u32 t;

    gpu_init();                                 /* root counter 1 counts scanlines: the timer */
    printf("hostfiles: host %s\n", host_present() ? "present" : "absent");
    if (!host_present()) {
        printf("hostfiles: run me with tools/psxapp.py run hostfiles\n");
        return 0;
    }

    t = HBLANKS();
    for (i = 0; i < 20; i++)
        host_present();
    printf("host_present: %d us each\n", ms(t) * 50);

    n = host_save("hello.txt", msg, 23);
    check("save hello.txt", n == 23);
    for (i = 0; i < 64; i++)
        buf[i] = 0;
    t = HBLANKS();
    n = host_load("hello.txt", buf, 63);
    printf("load of 23 bytes (open, read, close): %d ms\n", ms(t));
    check("load hello.txt", n == 23 && buf[0] == 'h' && buf[22] == '\n');

    host_save("log/append.bin", buf, 0);        /* empty, then append to it */
    fd = host_open("log/append.bin", HOST_APPEND);
    check("open log/append.bin to append", fd >= 0);
    t = HBLANKS();
    for (i = 0; i < 10; i++)
        host_write(fd, &i, 4);
    printf("4-byte write: %d ms each\n", ms(t) / 10);
    host_close(fd);

    fd = host_open("log/append.bin", HOST_READ);
    check("seek to the end gives the size", host_seek(fd, 0, HOST_END) == 40);
    check("seek to 8", host_seek(fd, 8, HOST_SET) == 8);
    n = host_read(fd, buf, 8);
    check("read after seek", n == 8 && buf[0] == 2 && buf[4] == 3);
    check("read at the end gives 0", host_seek(fd, 0, HOST_END) == 40 && host_read(fd, buf, 8) == 0);
    host_close(fd);

    check("open a missing file fails", host_open("no/such/file", HOST_READ) < 0);
    check("a name with .. is refused", host_open("../escape", HOST_WRITE) < 0);
    check("a closed handle is refused", host_read(fd, buf, 4) < 0);

    for (i = 0; i < BIG; i++)
        big[i] = (unsigned char)(i * 7 + (i >> 8));
    t = HBLANKS();
    n = host_save("big.bin", big, BIG);
    i = ms(t);
    printf("save 48 KB: %d ms (%d KB/s)\n", i, i ? 48 * 1000 / i : 0);
    check("save big.bin", n == BIG);
    t = HBLANKS();
    n = host_load("big.bin", back, BIG);
    i = ms(t);
    printf("load 48 KB: %d ms (%d KB/s)\n", i, i ? 48 * 1000 / i : 0);
    for (i = 0; i < BIG && back[i] == big[i]; i++)
        ;
    check("load big.bin matches", n == BIG && i == BIG);

    t = HBLANKS();
    fd = host_open("big.bin", HOST_READ);
    for (i = 0; i < 24; i++)
        host_read(fd, back, 2048);
    host_close(fd);
    i = ms(t);
    printf("24 reads of 2 KB: %d ms (%d ms each)\n", i, i / 24);

    printf("hostfiles: %s\n", fails ? "FAILED" : "ALL PASSED");
    return 0;
}
