/*
 * int host_call(int op, int a, int b, int c) (host.c): break 1008. The monitor stops the program and reports
 * it; the host sees this instruction at the stop's pc, serves op with a, b, c (a0..a3), puts the result in
 * v0 and continues after the break. tools/psxpipe/host.py has the other half (HOSTCALL).
 */
#include "regdef.h"
	.set	noreorder
	.text

	.globl	host_call
	.ent	host_call
host_call:
	li	v0, -1
	.word	0x03F0000D		/* break 1008 */
	j	ra
	nop
	.end	host_call
