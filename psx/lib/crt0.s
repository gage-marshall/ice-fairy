/* Program entry: call main(), then stop at a break so the monitor reports the exit. */
#include "regdef.h"
	.set	noreorder
	.text
	.globl	_start
	.ent	_start
_start:
	addiu	sp, sp, -24
	jal	main
	nop
	move	a0, v0
1:	break	0x3FF			/* "exited": the monitor stops here, v0/a0 = main's return value */
	b	1b
	nop
	.end	_start
