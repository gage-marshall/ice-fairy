/*
 * Logic analyzer: a PIO state machine samples GPIO 0-31 into RAM, optionally after a trigger, and the
 * samples go to the host as CAPTURE_DATA frames (u32 offset, then raw little-endian words).
 *   trigger 0: now   1: /CS0 falls   2: /RESET rises (console boot)
 *   divider: PIO clock divider (1 = one sample per system clock)
 */
#include "bus.h"
#include "hardware/dma.h"
#include "hardware/pio.h"
#include "pins_gen.h"
#include "pipe.h"

#if PICO_RP2040
#define CAP_MAX 4096u                   /* 16 KB */
#else
#define CAP_MAX 8192u                   /* 32 KB */
#endif

static uint32_t buf[CAP_MAX];
static int dma_ch = -1;
static uint sm = 1, prog_off;
static bool loaded, running;
static uint32_t count, sent;

bool cap_start(uint8_t trigger, uint32_t samples, uint32_t divider)
{
    PIO pio = pio0;
    if (running || trigger > 2 || samples == 0 || samples > CAP_MAX || divider == 0 || divider > 65535)
        return false;
    if (loaded)
        pio_remove_program(pio, &(struct pio_program){.length = 2, .origin = -1}, prog_off);
    uint16_t prog[2] = {
        trigger == 1 ? pio_encode_wait_gpio(false, PIN_NCS0)
        : trigger == 2 ? pio_encode_wait_gpio(true, PIN_NRESET) : pio_encode_nop(),
        pio_encode_in(pio_pins, 32),    /* autopush every 32 bits */
    };
    struct pio_program p = {.instructions = prog, .length = 2, .origin = -1};
    prog_off = pio_add_program(pio, &p);
    loaded = true;

    pio_sm_config c = pio_get_default_sm_config();
    sm_config_set_wrap(&c, prog_off + 1, prog_off + 1);
    sm_config_set_in_pins(&c, 0);
    sm_config_set_in_shift(&c, false, true, 32);
    sm_config_set_fifo_join(&c, PIO_FIFO_JOIN_RX);
    sm_config_set_clkdiv_int_frac(&c, divider, 0);
    pio_sm_init(pio, sm, prog_off, &c);

    if (dma_ch < 0)
        dma_ch = dma_claim_unused_channel(true);
    dma_channel_config d = dma_channel_get_default_config(dma_ch);
    channel_config_set_transfer_data_size(&d, DMA_SIZE_32);
    channel_config_set_read_increment(&d, false);
    channel_config_set_write_increment(&d, true);
    channel_config_set_dreq(&d, pio_get_dreq(pio, sm, false));
    dma_channel_configure(dma_ch, &d, buf, &pio->rxf[sm], samples, true);
    count = samples;
    sent = 0;
    running = true;
    pio_sm_set_enabled(pio, sm, true);
    return true;
}

void cap_poll(void)
{
    if (!running || dma_channel_is_busy(dma_ch))
        return;
    pio_sm_set_enabled(pio0, sm, false);
    while (sent < count && link_out_free() > 1100) {   /* 256 samples per frame, as room allows */
        uint32_t n = count - sent > 256 ? 256 : count - sent;
        static uint32_t frame[257];
        frame[0] = sent;
        for (uint32_t i = 0; i < n; i++)
            frame[1 + i] = buf[sent + i];
        link_send(OP_CAPTURE_DATA, 0, 0, frame, 4 + 4 * n);
        sent += n;
    }
    if (sent == count)
        running = false;
}
