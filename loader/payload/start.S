/* SPDX-License-Identifier: GPL-2.0-only */
/* DP6 kernel boot payload entry + dummy exception vectors. Linked at 0xACE00000 (P2). */
	.section .text.start,"ax"
	.global _start
_start:
	mov.l	.Lsp, r15
	mov.l	.Lmain, r0
	jsr	@r0
	nop
1:	bra	1b
	nop
	.align 2
.Lsp:	.long	0xACE0F000
.Lmain:	.long	_payload_main

/* every exception or interrupt that reaches these vectors reboots the machine */
	.section .vec100,"ax"
	mov.l	.Lrst1, r0
	jmp	@r0
	nop
	.align 2
.Lrst1:	.long	0xA0000000

	.section .vec400,"ax"
	mov.l	.Lrst2, r0
	jmp	@r0
	nop
	.align 2
.Lrst2:	.long	0xA0000000

	.section .vec600,"ax"
	mov.l	.Lrst3, r0
	jmp	@r0
	nop
	.align 2
.Lrst3:	.long	0xA0000000
