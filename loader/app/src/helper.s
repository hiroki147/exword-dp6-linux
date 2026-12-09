/* SPDX-License-Identifier: GPL-2.0-only */
	.text
	.align	2
	.global	_dcache_wb_inv
/* void dcache_wb_inv(void *addr, int lines): ocbp each 32-byte line */
_dcache_wb_inv:
1:	.word	0x0493			! ocbp @r4
	add	#32, r4
	dt	r5
	bf	1b
	rts
	nop
