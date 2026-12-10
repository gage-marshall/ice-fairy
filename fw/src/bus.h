/* EXP1 bus: core 1 serves reads from a lookup table; a PIO state machine captures writes. */
#pragma once
#include <stdint.h>

#define WIN_SIZE 0x2000u        /* the 8 KB window (A0-A12), mirrored across /CS0's range */

void bus_init(void);

/* R space: what the PSX reads at window offset `off` */
void bus_set_byte(uint32_t off, uint8_t v);
void bus_set_bytes(uint32_t off, const uint8_t *p, uint32_t n);

/* W space: captured writes, oldest first. Returns how many were taken (each: offset << 8 | byte). */
uint32_t bus_take_writes(uint32_t *out, uint32_t max);
uint32_t bus_write_overflows(void);

/* open-drain lines to the console */
void bus_drive_reset(int asserted);
void bus_drive_irq10(int asserted);
int bus_reset_line_low(void);    /* console in reset or powered off */
