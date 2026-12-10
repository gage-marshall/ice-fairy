/*
 * mon0: minimal test payload for stage 0. Proves the takeover; the real monitor replaces it.
 *
 * mon_break is where the debug exception vector (0x80000040) jumps when the COP0 execution breakpoint
 * at 0x80030000 fires: the kernel is up, the shell has been copied but not run. We are in exception
 * context (k0/k1 free, interrupts masked by the exception). Disarm the breakpoint, then leave the
 * exception with rfe straight into mon_main, never returning to the shell.
 */
#include "regdef.h"

	.set	noreorder
	.text

	.globl	mon_break
	.ent	mon_break
mon_break:
	mtc0	zero, $7		/* DCIC = 0: breakpoint off */
	nop
	la	k0, mon_main
	j	k0
	rfe				/* in the delay slot: pop SR's interrupt/mode stack */
	.end	mon_break
