/* SPDX-License-Identifier: GPL-2.0-only */
/* DP6 Linux boot payload. Linked at 0xACE00000, runs uncached (P2) with the OS frozen.
 *
 * Takes the machine from the OS: blocks interrupts and exceptions, stops the DMA controller
 * and the timers, masks every interrupt source, turns the MMU off, copies the kernel to its
 * final place through the uncached alias, writes the command line into the zero page,
 * invalidates all caches (no write-back: nothing the OS left in them is needed), and jumps to
 * the kernel entry. Never returns.
 */
typedef unsigned int u32;
typedef unsigned short u16;
typedef unsigned char u8;

#define R8(a)  (*(volatile u8 *)(a))
#define R16(a) (*(volatile u16 *)(a))
#define R32(a) (*(volatile u32 *)(a))

#define PARAM_ADDR	0xACE0F100u

struct boot_param {
	u32 src;	/* P2 address of the staged kernel body */
	u32 dst;	/* P2 address of the final place */
	u32 size;	/* bytes */
	u32 entry;	/* P1 address */
	char cmdline[224];
};

#define ZERO_PAGE_CMDLINE_OFFSET	0x100u
#define CMDLINE_MAX			223u

static const u32 dmac_chcr[6] = {
	0xFE00802C, 0xFE00803C, 0xFE00804C, 0xFE00805C, 0xFE00807C, 0xFE00808C
};

void payload_main(void)
{
	struct boot_param *p = (struct boot_param *)PARAM_ADDR;
	volatile u32 sr_block = 0x500000F0u, vbr = 0xACE02000u;
	volatile u32 *src, *dst;
	u32 i, words, ccr;

	__asm__ volatile("ldc %0, sr" :: "r"(sr_block));
	__asm__ volatile("ldc %0, vbr" :: "r"(vbr));

	/* DMA controller off, every channel disabled */
	R16(0xFE008060) = 0;
	for (i = 0; i < 6; i++)
		R32(dmac_chcr[i]) = R32(dmac_chcr[i]) & ~1u;
	/* interrupt sources masked */
	for (i = 0; i < 13; i++)
		R8(0xA4080080u + i * 4) = 0xFF;
	R8(0xA4140044) = 0xFF;
	/* A44D timers stopped, their interrupts off */
	for (i = 0; i < 6; i++) {
		R8(0xA44D0030u + i * 0x20 + 0xC) = 0;
		R8(0xA44D0030u + i * 0x20) = 0;
	}
	/* MMU off */
	R32(0xFF000010) = (R32(0xFF000010) & ~1u) | 4u;
	{
		register u32 a __asm__("r2") = 0xA0000000u;
		__asm__ volatile(".word 0x02e3\n nop\n nop\n nop\n nop\n nop\n nop\n nop\n nop" :: "r"(a));
	}

	/* copy the kernel (uncached to uncached) */
	src = (volatile u32 *)p->src;
	dst = (volatile u32 *)p->dst;
	words = (p->size + 3) / 4;
	for (i = 0; i < words; i++)
		dst[i] = src[i];
	/* The first page of the image is the zero page. Its built-in defaults (a boot loader type and
	 * a made-up initrd place) must not reach the kernel: clear it, then set the command line. */
	{
		volatile u32 *zp = (volatile u32 *)p->dst;
		volatile u8 *z = (volatile u8 *)(p->dst + ZERO_PAGE_CMDLINE_OFFSET);

		for (i = 0; i < 0x1000u / 4; i++)
			zp[i] = 0;

		for (i = 0; i < CMDLINE_MAX && p->cmdline[i]; i++)
			z[i] = (u8)p->cmdline[i];
		z[i] = 0;
	}

	/* invalidate the operand and instruction caches without write-back (CCR.OCI, CCR.ICI) */
	ccr = R32(0xFF00001C);
	R32(0xFF00001C) = ccr | 0x808u;
	__asm__ volatile(".word 0x00ab\n nop\n nop\n nop\n nop" ::: "memory");	/* synco */

	{
		void (*entry)(void) = (void (*)(void))p->entry;

		entry();
	}
	for (;;)
		;
}
