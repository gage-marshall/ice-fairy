/*
 * EXP1 bus.
 *
 * Reads (core 1, firmware path A of docs/firmware.md): a tight loop reads all of bank 0, extracts the
 * 13-bit address field (A0-A12 permuted onto GP4..GP16, see pins_gen.h), looks the field up in `table`
 * (a pre-shifted GPIO word for the byte at that address) and drives it, enabling the data drivers only
 * while /CS0 and /RD are both low. The address is stable before /RD falls, so the data is already on the
 * pins when the strobe arrives.
 *
 * Writes (PIO + DMA): a state machine waits for /WR0 to fall, skips the cycle unless /CS0 is low, waits
 * to mid-strobe, samples bank 0 and pushes it. DMA moves samples into a ring that core 0 drains.
 */
#include "bus.h"

#include "hardware/dma.h"
#include "hardware/gpio.h"
#include "hardware/pio.h"
#include "hardware/structs/sio.h"
#include "pico/multicore.h"
#include "pins_gen.h"

#define CS_RD_MASK ((1u << PIN_NCS0) | (1u << PIN_NRD))
#if PICO_RP2040
#define WR_RING_WORDS 4096u                     /* 16 KB: ~1 ms of back-to-back bus writes */
#define WR_RING_BITS 14
#else
#define WR_RING_WORDS 8192u                     /* 32 KB: ~2 ms of back-to-back bus writes */
#define WR_RING_BITS 15
#endif
/* The DMA's ring size is a 4-bit field: 2^15 bytes is the most it wraps, and channel_config_set_ring does
   not mask, so 16 (a 64 KB ring, as the RP2350 once had) became "no wrap" (and set RING_SEL): after 16384
   bus writes the DMA ran off the ring through RAM and the firmware hung. */
_Static_assert(WR_RING_BITS <= 15, "the DMA cannot wrap a ring larger than 32 KB");
_Static_assert(WR_RING_WORDS * 4 == 1u << WR_RING_BITS, "the ring's size and its wrap bits disagree");

static uint32_t table[WIN_SIZE];                /* address field -> GPIO word (data pins only) */
static uint16_t field_of_off[WIN_SIZE];         /* window offset -> address field */
static uint16_t off_of_field[WIN_SIZE];         /* address field -> window offset */
static uint32_t gpio_of_byte[256];
static uint32_t wr_ring[WR_RING_WORDS] __attribute__((aligned(WR_RING_WORDS * 4)));
static uint32_t wr_tail;                        /* next ring index core 0 reads */
static uint32_t wr_overflows;
static int wr_dma;
#if PICO_RP2040
static int wr_rearm;                            /* RP2040 has no endless DMA: a second channel reloads the count */
static uint32_t wr_count = 0xFFFFFFFFu;
#endif

/* ------------------------------------------------------------------------------------- reads */

static void __not_in_flash_func(core1_bus_loop)(void)
{
    const uint32_t *t = table;
    for (;;) {
        uint32_t in = sio_hw->gpio_in;
        sio_hw->gpio_out = t[(in >> ADDR_SHIFT) & (WIN_SIZE - 1)];
        if (in & CS_RD_MASK)
            sio_hw->gpio_oe_clr = DATA_MASK;
        else
            sio_hw->gpio_oe_set = DATA_MASK;
    }
}

void bus_set_byte(uint32_t off, uint8_t v)
{
    table[field_of_off[off & (WIN_SIZE - 1)]] = gpio_of_byte[v];
}

void bus_set_bytes(uint32_t off, const uint8_t *p, uint32_t n)
{
    while (n--)
        bus_set_byte(off++, *p++);
}

/* ------------------------------------------------------------------------------------- writes */

static void start_write_capture(void)
{
    PIO pio = pio0;
    uint sm = 0;
    /* built here rather than in a .pio file so the pin numbers come from pins_gen.h */
    uint16_t prog[] = {
        pio_encode_wait_gpio(false, PIN_NWR0),  /* 0: /WR0 falls */
        pio_encode_jmp_pin(5),                  /* 1: /CS0 high: another device's write */
        pio_encode_nop() | pio_encode_delay(7), /* 2: to mid-strobe (8 cycles at the divider below) */
        pio_encode_in(pio_pins, 32),            /* 3: sample bank 0 */
        pio_encode_push(false, false),          /* 4 */
        pio_encode_wait_gpio(true, PIN_NWR0),   /* 5: /WR0 rises (wrap) */
    };
    struct pio_program p = {.instructions = prog, .length = count_of(prog), .origin = -1};
    uint off = pio_add_program(pio, &p);

    pio_sm_config c = pio_get_default_sm_config();
    sm_config_set_wrap(&c, off, off + 5);
    sm_config_set_in_pins(&c, 0);
    sm_config_set_in_shift(&c, false, false, 32);
    sm_config_set_jmp_pin(&c, PIN_NCS0);
    sm_config_set_fifo_join(&c, PIO_FIFO_JOIN_RX);
    /* 16 ns per instruction at 250 MHz / 4: the sample lands ~150 ns into the strobe. The BIOS's write
       delay (15) gives ~470 ns strobes; STATUS.min_write_delay tells drivers how short they may go. */
    sm_config_set_clkdiv_int_frac(&c, 4, 0);
    pio_sm_init(pio, sm, off, &c);

    wr_dma = dma_claim_unused_channel(true);
    dma_channel_config d = dma_channel_get_default_config(wr_dma);
    channel_config_set_transfer_data_size(&d, DMA_SIZE_32);
    channel_config_set_read_increment(&d, false);
    channel_config_set_write_increment(&d, true);
    channel_config_set_ring(&d, true, WR_RING_BITS);   /* wrap the write address around the ring */
    channel_config_set_dreq(&d, pio_get_dreq(pio, sm, false));
#if PICO_RP2040
    /* 2^32 - 1 transfers, then the chained channel writes the count back and retriggers. The write address
       is left where it stopped (inside the ring), so the ring carries on seamlessly. */
    wr_rearm = dma_claim_unused_channel(true);
    channel_config_set_chain_to(&d, wr_rearm);
    dma_channel_config r = dma_channel_get_default_config(wr_rearm);
    channel_config_set_transfer_data_size(&r, DMA_SIZE_32);
    channel_config_set_read_increment(&r, false);
    channel_config_set_write_increment(&r, false);
    dma_channel_configure(wr_rearm, &r, &dma_hw->ch[wr_dma].al1_transfer_count_trig, &wr_count, 1, false);
    dma_channel_configure(wr_dma, &d, wr_ring, &pio->rxf[sm], wr_count, true);
#else
    dma_channel_configure(wr_dma, &d, wr_ring, &pio->rxf[sm], dma_encode_endless_transfer_count(), true);
#endif
    pio_sm_set_enabled(pio, sm, true);
}

uint32_t bus_take_writes(uint32_t *out, uint32_t max)
{
    uint32_t head = ((uint32_t)dma_hw->ch[wr_dma].write_addr - (uint32_t)wr_ring) / 4;
    uint32_t n = 0;

    if (((head - wr_tail) & (WR_RING_WORDS - 1)) > WR_RING_WORDS - 64)
        wr_overflows++;                         /* about to lap us: core 0 fell behind */
    while (wr_tail != head && n < max) {
        uint32_t s = wr_ring[wr_tail];
        uint32_t v = 0;
        for (int i = 0; i < 8; i++)
            v |= ((s >> DATA_PINS[i]) & 1u) << i;
        out[n++] = (uint32_t)off_of_field[(s >> ADDR_SHIFT) & (WIN_SIZE - 1)] << 8 | v;
        wr_tail = (wr_tail + 1) & (WR_RING_WORDS - 1);
    }
    return n;
}

uint32_t bus_write_overflows(void) { return wr_overflows; }

/* ------------------------------------------------------------------------------------- lines */

void bus_drive_reset(int asserted)
{
    if (asserted) sio_hw->gpio_oe_set = 1u << PIN_NRESET;      /* out is 0: open-drain low */
    else sio_hw->gpio_oe_clr = 1u << PIN_NRESET;
}

void bus_drive_irq10(int asserted)
{
    if (asserted) sio_hw->gpio_oe_set = 1u << PIN_NIRQ10;
    else sio_hw->gpio_oe_clr = 1u << PIN_NIRQ10;
}

int bus_reset_line_low(void) { return !gpio_get(PIN_NRESET); }

/* ------------------------------------------------------------------------------------- init */

void bus_init(void)
{
    for (uint32_t b = 0; b < 256; b++) {
        uint32_t w = 0;
        for (int i = 0; i < 8; i++)
            if (b & (1u << i)) w |= 1u << DATA_PINS[i];
        gpio_of_byte[b] = w;
    }
    for (uint32_t f = 0; f < WIN_SIZE; f++) {
        uint32_t off = 0;
        for (int i = 0; i < ADDR_FIELD_BITS; i++)
            if (f & (1u << i)) off |= 1u << ADDR_BITS[i];
        off_of_field[f] = off;
        field_of_off[off] = f;
        table[f] = 0;
    }

    /* every bus pin is a plain input; data, /IRQ10 and /RESET are SIO outputs driven low when enabled.
       No pulls: the console drives the bus and pulls /IRQ10 and /RESET up. */
    for (uint pin = 0; pin <= 28; pin++) {
        if (pin >= 23 && pin <= 25)
            continue;                           /* not on the module's edge */
        gpio_init(pin);
        gpio_disable_pulls(pin);
    }
    sio_hw->gpio_out = 0;
    sio_hw->gpio_oe_clr = 0xFFFFFFFFu;

    start_write_capture();
    multicore_launch_core1(core1_bus_loop);
}
