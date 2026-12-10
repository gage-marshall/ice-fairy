/*
 * PSX-PIO board firmware: a dumb pipe between the PlayStation's parallel port (EXP1) and a host over USB.
 * Core 1 serves bus reads (bus.c). Core 0 runs everything else: write capture drain, the window's state
 * (window.c), USB and the host link (link.c), the logic analyzer (capture.c).
 */
#include "bus.h"
#include "hardware/clocks.h"
#include "hardware/vreg.h"
#include "pico/stdlib.h"
#include "pipe.h"

/* the read loop's speed is the bus margin. 250 MHz is a mild overclock on the RP2350 (rated 150) and a firm
   one on the RP2040 (rated 133; 250 at 1.20 V is common but not guaranteed). The PIO dividers assume it. */
#define SYS_KHZ 250000

int main(void)
{
    vreg_set_voltage(VREG_VOLTAGE_1_20);
    sleep_ms(2);
    set_sys_clock_khz(SYS_KHZ, true);

    bus_init();
    win_init();
    link_init();
    for (;;) {
        win_poll();
        link_poll();
        cap_poll();
    }
}
