/* Monitor message types and codes (docs/monitor.md). Shared knowledge with tools/psx/monitor.py. */
#ifndef MON_H
#define MON_H

#define MON_VERSION     1

/* PSX -> host */
#define MON_HELLO       0x0400  /* u32 version, u32 base, u32 end */
#define MON_ACK         0x0401  /* u32 status */
#define MON_DATA        0x0402  /* bytes (peek, vram) */
#define MON_STOP        0x0403  /* u32 reason, 38 words frame */
#define MON_EXEC        0x0404  /* u32 pc: a program is starting (sent with tag 0); also the request below */

/* host -> PSX */
#define MON_PING        0x0410  /* u32 cookie -> ACK(cookie) */
#define MON_PEEK        0x0411  /* u32 addr, u32 len -> DATA */
#define MON_POKE        0x0412  /* u32 addr, bytes -> ACK */
#define MON_POKE_PAGES  0x0413  /* u32 addr, u32 first_page, u32 len -> ACK */
/*      MON_EXEC        0x0404     u32 first_page: PS-X EXE in pages -> ACK, then MON_EXEC(pc) */
#define MON_HALT        0x0415  /* -> STOP(halt) */
#define MON_CONT        0x0416  /* -> ACK, program resumes */
#define MON_REGS        0x0417  /* -> STOP(regs) */
#define MON_SETREG      0x0418  /* u32 index, u32 value (frame index) -> ACK */
#define MON_VRAM        0x0419  /* u32 y<<16|x, u32 h<<16|w -> DATA (15-bit pixels) */
#define MON_BREAK       0x041A  /* u32 addr (0 = clear): one-shot execute breakpoint -> ACK */
#define MON_DISCBOOT    0x041B  /* u32 first_page, u32 len: the loader (discboot.bin) -> ACK, then MON_EXEC(pc) */
#define DISCBOOT_BASE   0x801F8000      /* where the loader is copied and called; its buffer follows */

/* STOP reasons */
#define MON_STOP_HALT    1
#define MON_STOP_BREAK   2
#define MON_STOP_CRASH   3
#define MON_STOP_HWBREAK 4
#define MON_STOP_REGS    5

/* ACK status */
#define MON_E_PAGE      1       /* a page never arrived */
#define MON_E_FORMAT    2       /* not a PS-X EXE / bad addresses */
#define MON_E_BUSY      3       /* a program is running: reset first */
#define MON_E_IDLE      4       /* no program stopped */
#define MON_E_UNKNOWN   5
#define MON_E_DISC      6       /* disc boot: no disc, never judged, or a read failed */
#define MON_E_LOCKED    7       /* disc boot: no regional unlock made ReadN work */
#define MON_E_NOFILE    8       /* disc boot: the boot file is not in the root directory */

/* frame layout (words): reason, r1..r31 at their register numbers, hi, lo, epc, cause, sr, badvaddr */
#define F_REASON  0
#define F_HI      32
#define F_LO      33
#define F_EPC     34
#define F_CAUSE   35
#define F_SR      36
#define F_BADV    37

#endif
