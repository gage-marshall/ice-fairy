/*
 * Stage 0, part 1: the EXP1 boot header and the entry point the BIOS calls.
 *
 * Linked at 0xBF000000 (the window through KSEG1), so this is offset 0 of the 2 KB boot image:
 *   0x000-0x07F  zero: no "PIO SHELL" ID, so the BIOS's post-boot hook stays off
 *   0x080        pre-boot entry point (the BIOS calls [0x1F000080] from boot_main, main.c:439)
 *   0x084        the license string exp_preboot_present() compares
 *   0x100-       code (this file's stage0_entry, then stage0.c)
 *
 * Runs right after reset: no kernel, no A0/B0/C0 tables. The BIOS's boot stack (0x801FFF00) is live.
 */
#include "regdef.h"

	.set	noreorder
	.text

	.globl	_boot_header
_boot_header:
	.space	0x80
	.word	stage0_entry
	.ascii	"Licensed by Sony Computer Entertainment Inc."
	.space	0x100 - 0x84 - 44		/* zero to 0x100 */

/*
 * void stage0_entry(void): called by the BIOS with ra = its return address. A plain C call into
 * stage0_main with a frame for ra; whatever stage0_main decides, we return to the BIOS.
 */
	.globl	stage0_entry
	.ent	stage0_entry
stage0_entry:
	addiu	sp, sp, -24
	sw	ra, 20(sp)
	jal	stage0_main
	nop
	lw	ra, 20(sp)
	addiu	sp, sp, 24
	j	ra
	nop
	.end	stage0_entry

/*
 * COP0 debug unit: execution breakpoint registers (see psx-spx "COP0 - Debug Registers").
 */
	.globl	cop0_set_bpc
	.ent	cop0_set_bpc
cop0_set_bpc:					/* BPC ($3): breakpoint on execute, address */
	mtc0	a0, $3
	j	ra
	nop
	.end	cop0_set_bpc

	.globl	cop0_set_bpcm
	.ent	cop0_set_bpcm
cop0_set_bpcm:					/* BPCM ($11): execute breakpoint mask */
	mtc0	a0, $11
	j	ra
	nop
	.end	cop0_set_bpcm

	.globl	cop0_set_dcic
	.ent	cop0_set_dcic
cop0_set_dcic:					/* DCIC ($7): debug and cache invalidate control */
	mtc0	a0, $7
	j	ra
	nop
	.end	cop0_set_dcic
