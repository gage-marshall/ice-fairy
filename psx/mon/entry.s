/*
 * Monitor: exception entry, frame save/restore, and small CPU helpers.
 *
 * Two ways in:
 *   mon_vector_debug    target of the debug vector 0x80000040 (stage 0 points it here). The first entry
 *                       is the takeover (COP0 break at 0x80030000): disarm and rfe into mon_boot. Later
 *                       entries are hardware breakpoints set by the host.
 *   mon_vector_general  target of 0x80000080 once mon_boot patches it: every interrupt, syscall and crash.
 *
 * Both save a full frame (mon_frame) and call mon_exception(frame) on the monitor's own stack. Its return
 * value decides the exit:
 *   0  chain: restore everything and run the kernel's original exception stub (interrupts, syscalls)
 *   1  resume: restore everything and return to frame EPC with rfe (after halt/continue, breakpoints)
 */
#include "regdef.h"

#define F_REASON  0
#define F_HI      (32 * 4)
#define F_LO      (33 * 4)
#define F_EPC     (34 * 4)
#define F_CAUSE   (35 * 4)
#define F_SR      (36 * 4)
#define F_BADV    (37 * 4)
#define R(n)      ((n) * 4)

	.set	noreorder
	.set	noat
	.text

	.globl	mon_vector_debug
	.ent	mon_vector_debug
mon_vector_debug:
	la	k0, mon_booted
	lw	k1, 0(k0)
	nop
	bne	k1, zero, 1f
	nop
	mtc0	zero, $7		/* takeover: DCIC = 0 */
	nop
	la	k0, mon_boot
	j	k0
	rfe				/* leave the exception straight into C; never back to the shell */
1:	b	mon_save
	li	k1, 1			/* reason 1: debug exception (hardware breakpoint) */
	.end	mon_vector_debug

	.globl	mon_vector_general
	.ent	mon_vector_general
mon_vector_general:
	li	k1, 0			/* reason 0: general exception */
mon_save:
	la	k0, mon_frame
	sw	k1, F_REASON(k0)
	sw	$1, R(1)(k0)
	sw	$2, R(2)(k0)
	sw	$3, R(3)(k0)
	sw	$4, R(4)(k0)
	sw	$5, R(5)(k0)
	sw	$6, R(6)(k0)
	sw	$7, R(7)(k0)
	sw	$8, R(8)(k0)
	sw	$9, R(9)(k0)
	sw	$10, R(10)(k0)
	sw	$11, R(11)(k0)
	sw	$12, R(12)(k0)
	sw	$13, R(13)(k0)
	sw	$14, R(14)(k0)
	sw	$15, R(15)(k0)
	sw	$16, R(16)(k0)
	sw	$17, R(17)(k0)
	sw	$18, R(18)(k0)
	sw	$19, R(19)(k0)
	sw	$20, R(20)(k0)
	sw	$21, R(21)(k0)
	sw	$22, R(22)(k0)
	sw	$23, R(23)(k0)
	sw	$24, R(24)(k0)
	sw	$25, R(25)(k0)
	sw	$28, R(28)(k0)
	sw	$29, R(29)(k0)
	sw	$30, R(30)(k0)
	sw	$31, R(31)(k0)
	mfhi	$1
	sw	$1, F_HI(k0)
	mflo	$1
	sw	$1, F_LO(k0)
	mfc0	$1, $14
	nop
	sw	$1, F_EPC(k0)
	mfc0	$1, $13
	nop
	sw	$1, F_CAUSE(k0)
	mfc0	$1, $12
	nop
	sw	$1, F_SR(k0)
	mfc0	$1, $8
	nop
	sw	$1, F_BADV(k0)
	la	sp, mon_stack + 1024 - 16
	jal	mon_exception
	move	a0, k0
	move	k1, v0			/* action survives the restore */
	la	k0, mon_frame
	lw	$1, F_HI(k0)
	nop
	mthi	$1
	lw	$1, F_LO(k0)
	nop
	mtlo	$1
	lw	$1, R(1)(k0)
	lw	$2, R(2)(k0)
	lw	$3, R(3)(k0)
	lw	$4, R(4)(k0)
	lw	$5, R(5)(k0)
	lw	$6, R(6)(k0)
	lw	$7, R(7)(k0)
	lw	$8, R(8)(k0)
	lw	$9, R(9)(k0)
	lw	$10, R(10)(k0)
	lw	$11, R(11)(k0)
	lw	$12, R(12)(k0)
	lw	$13, R(13)(k0)
	lw	$14, R(14)(k0)
	lw	$15, R(15)(k0)
	lw	$16, R(16)(k0)
	lw	$17, R(17)(k0)
	lw	$18, R(18)(k0)
	lw	$19, R(19)(k0)
	lw	$20, R(20)(k0)
	lw	$21, R(21)(k0)
	lw	$22, R(22)(k0)
	lw	$23, R(23)(k0)
	lw	$24, R(24)(k0)
	lw	$25, R(25)(k0)
	lw	$28, R(28)(k0)
	lw	$29, R(29)(k0)
	lw	$30, R(30)(k0)
	lw	$31, R(31)(k0)
	bne	k1, zero, 2f
	nop
	la	k0, mon_kernel_stub	/* chain: the kernel's own 4-instruction stub, copied by mon_boot */
	j	k0
	nop
2:	lw	k0, F_EPC(k0)
	nop
	j	k0
	rfe
	.end	mon_vector_general

/* void mon_jump(pc, sp, gp): start a program. a0 = a1 = 0 (argc/argv), ra = 0. Never returns. */
	.globl	mon_jump
	.ent	mon_jump
mon_jump:
	move	t0, a0
	move	sp, a1
	move	gp, a2
	move	a0, zero
	move	a1, zero
	j	t0
	move	ra, zero
	.end	mon_jump

/* void mon_enable_irqs(void): SR |= IEc | IM2, so the program runs with hardware interrupts on and the
   monitor gets its look at every interrupt. The takeover happens while the BIOS still has them off.
   Also CU2: a disc boot passes through the shell's intro, which turns the GTE on (fx_init_gte) and leaves
   it on, so games may use it without InitGeom; the takeover comes before the shell, so set it here. */
	.globl	mon_enable_irqs
	.ent	mon_enable_irqs
mon_enable_irqs:
	mfc0	t0, $12
	lui	t1, 0x4000
	ori	t0, t0, 0x0401
	or	t0, t0, t1
	mtc0	t0, $12
	j	ra
	nop
	.end	mon_enable_irqs

/* void FlushCache(void): BIOS A(44h) */
	.globl	FlushCache
	.ent	FlushCache
FlushCache:
	li	t0, 0xA0
	j	t0
	li	t1, 0x44
	.end	FlushCache

/* COP0 breakpoint control */
	.globl	cop0_set_bpc
	.ent	cop0_set_bpc
cop0_set_bpc:
	mtc0	a0, $3
	j	ra
	nop
	.end	cop0_set_bpc

	.globl	cop0_set_bpcm
	.ent	cop0_set_bpcm
cop0_set_bpcm:
	mtc0	a0, $11
	j	ra
	nop
	.end	cop0_set_bpcm

	.globl	cop0_set_dcic
	.ent	cop0_set_dcic
cop0_set_dcic:
	mtc0	a0, $7
	j	ra
	nop
	.end	cop0_set_dcic

/*
 * mon_booted must read 0 at the first debug exception, before anything has run: it lives in .data,
 * which stage 0 copies. Frame and stack live in .bss, which mon_boot zeroes; the linker check keeps
 * everything below 0x8000E000.
 */
	.data
	.globl	mon_booted
mon_booted:
	.word	0
	.lcomm	mon_frame, 38 * 4
	.lcomm	mon_stack, 1024
