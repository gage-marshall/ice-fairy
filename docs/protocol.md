# PIO Pipe Protocol, v1 (draft)

The contract between the three ends of the pipe. It is written so that a PSX driver (game library, OS block/console
driver, the monitor) and a host program can each be implemented from this document alone.

```
 PSX software ──(L1: EXP1 window)── board ──(L2: USB frames)── host ──(L3 messages, end to end)── PSX software
```

- **L1, window:** what PSX code reads and writes at `0x1F000000`. Fixed by the board.
- **L2, link:** framed byte protocol between the board and the host over USB CDC (or a TCP socket to the emulator shim).
- **L3, messages:** typed messages between PSX software and the host. **The board never parses L3.** It moves bytes,
  pages and doorbells. That makes it a dumb pipe.

All multi-byte values are **little-endian**. "Counter" means a free-running `u32` that only increases (mod 2³²).

---

## L1: the window

### Electrical and timing

- EXP1 at `0x1F000000` (KUSEG), `0x9F000000` (KSEG0) or `0xBF000000` (KSEG1). The window is **8 KB, mirrored**
  every 8 KB across the 512 KB that /CS0 decodes. The R3000 has no data cache, so data accesses can use any alias.
  Code fetched from the window must use KSEG1 (`0xBF…`) to bypass the I-cache.
- 8-bit bus. A `lw`/`sw` becomes 4 byte cycles at ascending addresses. A `lh`/`sh`, 2.
- Timing (`0x1F801008`): the BIOS value `0x0013243F` is always safe. A driver may shorten the read delay after the
  board reports a measured-safe value (`STATUS.timing_hint`). **Never shorten the write delay below
  `STATUS.min_write_delay`:** the board samples writes mid-strobe.

### Reads and writes are separate spaces

**Reads never have side effects.** **Writes never change what reads return**, except through the documented
board reactions below. Read space (R) and write space (W) share addresses but are otherwise independent.

### R space (board → PSX)

| Offset | Size | Contents |
|---|---|---|
| `0x0000` | 0x80 | post-boot area. Must **not** hold the license string (keeps the BIOS "PIO SHELL" hook off) |
| `0x0080` | 4 | pre-boot entry point (normally `0xBF000100`) |
| `0x0084` | 0x2C | `"Licensed by Sony Computer Entertainment Inc."` |
| `0x00B0` | 0x50 | zero |
| `0x0100` | 0x700 | **stage 0** code (runs in place via KSEG1) |
| `0x0800` | 0x400 | **RX ring**: L3 messages host → PSX |
| `0x0C00` | 0x100 | **STATUS** block |
| `0x0D00` | 0x300 | reserved (reads 0) |
| `0x1000` | 0x1000 | **PAGE aperture**: the 4 KB page currently mapped |

`0x0000–0x07FF` is the **boot image**: the host uploads it, and the board serves it unchanged. Because the license
header is always present, **every console reset runs stage 0.** A host that wants a plain BIOS boot uploads a boot
image without the header.

### STATUS block (`0x0C00`)

| Offset | Field | Notes |
|---|---|---|
| `+0x00` | `magic` | `'P','I','P','E'` = `0x45504950` |
| `+0x04` | `version` | `1` |
| `+0x08` | `flags` | bit 0 host connected, bit 1 IRQ10 asserted, bit 2 page miss (last PAGE request unknown) |
| `+0x0C` | `page_mapped` | id of the page in the aperture, `0xFFFFFFFF` = none |
| `+0x10` | `rx_head` | counter: bytes the board has written into the RX ring |
| `+0x14` | `tx_limit` | counter: the PSX may send TX bytes (stream + TTY) while its own `tx_count < tx_limit` |
| `+0x18` | `time_us` | counter: board microseconds (free-running) |
| `+0x1C` | `timing_hint` | suggested `0x1F801008` value, `0` = keep BIOS value |
| `+0x20` | `min_write_delay` | minimum write-delay field (bits 0–3 of `0x1F801008`) |
| `+0x24` | `page_size` | `4096` |

**Torn reads:** a `lw` is four separate bus reads, and the board may update a field between them. Read counters and
`page_mapped` **twice and accept when equal**. Fields other than counters change only on the documented events.

### W space (PSX → board)

| Offset | Access | Register | Board reaction |
|---|---|---|---|
| `0x0F00` | `sw` | `PAGE` | map page `id` into the aperture, then set `STATUS.page_mapped = id` (or set the miss flag) |
| `0x0F04` | `sw` | `RX_TAIL` | counter: RX bytes the PSX has consumed. Frees ring space |
| `0x0F08` | `sw` | `IRQ_CTRL` | bit 0 enable IRQ10 on pending RX data. Bit 1 = acknowledge (release IRQ10) |
| `0x0F0C` | `sb` | `TTY` | append one console byte (fast path, no framing). Counts toward `tx_count` |
| `0x0F10` | `sw` | `EVENT` | forward a 32-bit code to the host (boot progress, driver id). Not flow-controlled |
| `0x1000–0x1FFF` | `sw`/`sb` | `STREAM` | append bytes to the TX stream **in bus order**. The address inside the aperture is ignored, so unrolled `sw` loops work |

- **Register commit:** a 32-bit register takes effect when its byte at offset +3 is written. Always use an aligned
  `sw`.
- **Ordering:** the board processes writes strictly in bus order.
- **Flow control:** the PSX keeps `tx_count` (STREAM + TTY bytes sent) and must not exceed `STATUS.tx_limit`.
  `EVENT` and the register writes are exempt.

### RX ring (`0x0800`, 1024 bytes)

- The board writes L3 messages at `rx_head mod 1024`, wrapping. The PSX reads from `rx_tail mod 1024` and writes
  `RX_TAIL`. The board never touches bytes in `[rx_tail, rx_head)`.
- Pending = `rx_head − rx_tail`. Empty when equal.
- With `IRQ_CTRL.enable` set, IRQ10 is **low exactly while data is pending**: the board releases it when
  `RX_TAIL` catches up with `rx_head` (or on `IRQ_CTRL` bit 1, acknowledge) and pulls it low again, a new edge,
  when more data arrives. The PSX latches edges in `I_STAT`, so a driver may consume messages by polling with
  interrupts off and still get an interrupt for the next one. In the handler: acknowledge `I_STAT` bit 10,
  drain the ring, write `RX_TAIL`.

### Paging

- Page ids are 32-bit and **chosen by the host** (L2 `PUT_PAGE`). The board stores up to `N` pages (reported by
  `HELLO`: 48 on the RP2350, 96 in the shim) and maps one at a time.
- Mapping takes ~30 µs on the board. The driver writes `PAGE`, then polls `STATUS.page_mapped` (with the torn-read
  rule) until it matches.
- Bulk download pattern: the host stages pages, then sends an L3 message naming them. The PSX maps each one and
  copies 4 KB with `lw` loops, then tells the host it's done (L3 `PAGES_DONE`) so the host can recycle them.

### Minimal driver (pseudocode)

```c
#define WIN      ((volatile u8 *)0x1F000000)
#define ST(off)  (*(volatile u32 *)(WIN + 0x0C00 + (off)))
#define REG(off) (*(volatile u32 *)(WIN + (off)))

u32 rd_stable(u32 off) { u32 a, b; do { a = ST(off); b = ST(off); } while (a != b); return a; }

void map_page(u32 id) { REG(0x0F00) = id; while (rd_stable(0x0C) != id) ; }

void send(const u32 *p, u32 n /* bytes, multiple of 4 */) {
    while (n) {
        while ((s32)(rd_stable(0x14) - tx_count) < 4) ;      /* wait for credit */
        *(volatile u32 *)(WIN + 0x1000) = *p++; tx_count += 4; n -= 4;
    }
}
```

---

## L2: board ↔ host link

Transport: USB CDC-ACM (one interface), or TCP to the emulator shim. Same bytes either way.

### Frame

| Field | Size | |
|---|---|---|
| `sync` | 2 | `0xA5 0x5A` |
| `op` | 1 | operation |
| `flags` | 1 | bit 0 = reply, bit 1 = error |
| `seq` | 2 | request number; replies echo it |
| `len` | 4 | payload length |
| payload | `len` | |
| `crc` | 4 | CRC-32 (IEEE) over `op..payload` |

On a CRC error or bad sync, the receiver scans forward for the next `A5 5A` and the sender's request times out and is
retried. USB already checks its packets, so this is for resynchronization, not line noise.

### Host → board

| op | Name | Payload | Board action |
|---|---|---|---|
| `0x01` | `HELLO` | — | reply: firmware version, protocol version, page capacity `N`, window timing info |
| `0x02` | `SET_BOOT` | ≤ 2048 B | load R `0x0000–0x07FF` |
| `0x03` | `PUT_PAGE` | `u32 id`, 4096 B | store a page (replaces an existing id) |
| `0x04` | `DROP_PAGES` | `u32 id[]` | free pages |
| `0x05` | `RX_PUT` | bytes | append to the RX ring. Error reply if it does not fit (host tracks `RX_TAIL` events) |
| `0x06` | `RESET` | `u16 ms` (0 = hold, `0xFFFF` = release) | drive /RESET |
| `0x07` | `IRQ` | `u8` 0 auto, 1 force-assert, 2 force-release | IRQ10 control (auto = RX-pending rule) |
| `0x08` | `STATUS` | — | reply: STATUS block contents, /RESET state, pages in use, buffer levels |
| `0x09` | `SET_TIMING` | `u32 hint`, `u32 min_wd` | set the STATUS hints |
| `0x10` | `CAPTURE` | `u8 trigger` (0 now, 1 /CS0 falls, 2 /RESET rises), `u32 samples` (≤ 8192), `u32 divider` | arm the logic analyzer. Data comes back as `CAPTURE_DATA` (`u32 offset`, raw bank-0 words) |
| `0x0F` | `BOOTSEL` | — | board only: reply, then reboot the RP2350 into its USB bootloader (to flash a new UF2) |

### Board → host

| op | Name | Payload |
|---|---|---|
| `0x81` | `TX_DATA` | STREAM bytes, in order |
| `0x82` | `TTY` | console bytes, in order |
| `0x83` | `EVENT` | `u32 reg`, `u32 value`, `u32 time_us`: `PAGE` requests and misses, `RX_TAIL`, `IRQ_CTRL`, `EVENT` writes |
| `0x84` | `CONSOLE_STATE` | `u8`: 0 off/in reset, 1 running. Sent on change |
| `0x85` | `CAPTURE_DATA` | logic-analyzer samples |
| `0x86` | `OVERFLOW` | a buffer overflowed (should not happen if the PSX respects `tx_limit`) |

TX and TTY bytes are interleaved on the wire in the order they arrived on the bus.

---

## L3: messages (PSX software ↔ host)

L3 messages ride in the TX stream (PSX → host) and the RX ring (host → PSX). The board treats them as opaque bytes.

### Header (8 bytes)

| Field | Size | |
|---|---|---|
| `type` | 2 | message type |
| `tag` | 2 | request id; responses echo it |
| `len` | 4 | payload bytes (the payload is padded with zeros to a multiple of 4) |

Messages in the RX ring are limited to 1016 payload bytes. Anything larger goes through pages.

### Type ranges

| Range | Channel | Defined in |
|---|---|---|
| `0x0000–0x00FF` | link control | here |
| `0x0100–0x01FF` | block device | here |
| `0x0200–0x02FF` | console | here |
| `0x0300–0x03FF` | bulk (memory, VRAM, files) | here |
| `0x0400–0x04FF` | monitor/debugger | `monitor.md` (to write) |
| `0x8000–0xFFFF` | application-defined | the application |

### Link control

| type | Dir | Payload |
|---|---|---|
| `0x0001 HELLO` | PSX→host | `u32 driver_id`, `u32 driver_version`, `u32 caps` |
| `0x0002 HELLO_ACK` | host→PSX | `u32 host_version`, `u32 caps` |
| `0x0003 PAGES_DONE` | PSX→host | `u32 id[]`: pages the PSX no longer needs |
| `0x0004 PING`/`0x0005 PONG` | both | `u32 cookie` |

### Block device

The host serves one or more images (a game's disc image, an OS's disk). Sectors are 2048 bytes.

| type | Dir | Payload |
|---|---|---|
| `0x0100 BLK_INFO` | PSX→host | `u32 dev` |
| `0x0101 BLK_INFO_R` | host→PSX | `u32 dev`, `u32 sectors`, `u32 sector_size`, `u32 flags` (bit 0 writable) |
| `0x0102 BLK_READ` | PSX→host | `u32 dev`, `u32 lba`, `u32 count` |
| `0x0103 BLK_READ_R` | host→PSX | `u32 status`, `u32 first_page`, `u32 bytes`: data in consecutive page ids |
| `0x0104 BLK_WRITE` | PSX→host | `u32 dev`, `u32 lba`, `u32 count`, then `count × 2048` data bytes |
| `0x0105 BLK_WRITE_R` | host→PSX | `u32 status` |

### Console

| type | Dir | Payload |
|---|---|---|
| `0x0200 CON_OUT` | PSX→host | bytes (framed alternative to the `TTY` register) |
| `0x0201 CON_IN` | host→PSX | bytes (keyboard input from the host) |

### Bulk

| type | Dir | Payload |
|---|---|---|
| `0x0300 BULK_PUT` | PSX→host | `u32 kind`, `u32 id`, then data (memory dumps, VRAM rects; `kind` says how to interpret) |
| `0x0301 BULK_GET` | PSX→host | `u32 kind`, `u32 id`: ask for a host object (a file, an EXE) |
| `0x0302 BULK_GET_R` | host→PSX | `u32 status`, `u32 first_page`, `u32 bytes` |

---

## Boot sequence (normative for stage 0 written against v1)

1. The BIOS pre-boot hook reads `0x1F000084` (license), calls `[0x1F000080]` = `0xBF000100`.
2. Stage 0 writes `EVENT = 0x5354_0000` ("ST", started), then pulls its payload with `PAGE` + aperture copies, from
   page ids that the host announced before releasing /RESET. Convention: **pages `0xB0070000…` hold the monitor image**,
   with page `0xB0070000` starting with `u32 size`, `u32 load_addr`, `u32 entry`.
3. Stage 0 installs whatever its payload requires (for the monitor: debug vector + COP0 breakpoint at `0x80030000`),
   writes `EVENT = 0x5354_0001`, and returns to the BIOS via `ra`.

The board does **not** hold /RESET at power-up: until the host uploads a boot image the window has no license header,
so the console boots normally with the board attached. The host uploads the boot image and payload, then pulses
/RESET; from then on every reset runs stage 0.

## Open items

- `timing_hint` / `min_write_delay` values: measure with the logic analyzer.
- Monitor/debugger messages (`0x04xx`): `monitor.md`.
- Whether the RX ring should grow (1 KB caps host→PSX messages, not bulk).
