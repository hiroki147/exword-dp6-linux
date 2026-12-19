// SPDX-License-Identifier: GPL-2.0-only
/*
 * CASIO EX-word DP10 SoC setup: interrupt controller.
 *
 * The INTC has the layout of the SH7724, but the sources differ. Only sources with a known
 * assignment are described, and of those only TMR0 (clock event) has been exercised on the
 * real device. See docs/linux/linux-hw-notes.md.
 */
#include <linux/init.h>
#include <linux/sh_intc.h>
#include <linux/irq.h>

enum {
	UNUSED = 0,

	/* interrupt sources */
	IRQ0, IRQ1, IRQ2, IRQ3, IRQ4, IRQ5, IRQ6, IRQ7,
	TMR0, TMR1, TMR2, TMR3, TMR4,
	KEY, LCDC, RTC_PRI, USB0,
};

static struct intc_vect vectors[] __initdata = {
	INTC_VECT(IRQ0, 0x600), INTC_VECT(IRQ1, 0x620),
	INTC_VECT(IRQ2, 0x640), INTC_VECT(IRQ3, 0x660),
	INTC_VECT(IRQ4, 0x680), INTC_VECT(IRQ5, 0x6a0),
	INTC_VECT(IRQ6, 0x6c0), INTC_VECT(IRQ7, 0x6e0),

	INTC_VECT(LCDC, 0x480),		/* frame end */
	INTC_VECT(TMR3, 0x900),
	INTC_VECT(TMR0, 0x9e0),
	INTC_VECT(RTC_PRI, 0xaa0),
	INTC_VECT(KEY, 0xbe0),
	INTC_VECT(TMR1, 0xc20),
	INTC_VECT(TMR2, 0xc40),
	INTC_VECT(TMR4, 0xd00),
	INTC_VECT(USB0, 0xa20),		/* DP6: USB device port */
};

static struct intc_mask_reg mask_registers[] __initdata = {
	{ 0xa4080088, 0xa40800c8, 8, /* IMR2 / IMCR2 */
	  { 0, 0, 0, 0, 0, 0, 0, TMR3 } },
	{ 0xa4080094, 0xa40800d4, 8, /* IMR5 / IMCR5 */
	  { KEY, 0, 0, 0, 0, TMR2, TMR1, 0 } },
	{ 0xa4080098, 0xa40800d8, 8, /* IMR6 / IMCR6 */
	  { 0, 0, 0, TMR4, TMR0, 0, 0, 0 } },
	{ 0xa40800a0, 0xa40800e0, 8, /* IMR8 / IMCR8 */
	  { 0, 0, LCDC, 0, 0, 0, 0, 0 } },
	{ 0xa40800a4, 0xa40800e4, 8, /* IMR9 / IMCR9 */
	  { 0, 0, 0, 0, 0, 0, USB0, 0 } },
	{ 0xa40800a8, 0xa40800e8, 8, /* IMR10 / IMCR10 */
	  { 0, 0, 0, 0, 0, 0, RTC_PRI, 0 } },
	{ 0xa4140044, 0xa4140064, 8, /* INTMSK00 / INTMSKCLR00 */
	  { IRQ0, IRQ1, IRQ2, IRQ3, IRQ4, IRQ5, IRQ6, IRQ7 } },
};

static struct intc_prio_reg prio_registers[] __initdata = {
	{ 0xa408000c, 0, 16, 4, /* IPRD */ { 0, 0, LCDC, 0 } },
	{ 0xa4080010, 0, 16, 4, /* IPRE */ { 0, 0, TMR3, 0 } },
	{ 0xa4080014, 0, 16, 4, /* IPRF */ { KEY, 0, USB0, 0 } },
	{ 0xa4080018, 0, 16, 4, /* IPRG */ { 0, TMR1, TMR2, 0 } },
	{ 0xa4080020, 0, 16, 4, /* IPRI */ { TMR4, 0, 0, 0 } },
	{ 0xa4080024, 0, 16, 4, /* IPRJ */ { TMR0, 0, 0, 0 } },
	{ 0xa4080028, 0, 16, 4, /* IPRK */ { RTC_PRI, 0, 0, 0 } },
	{ 0xa4140010, 0, 32, 4, /* INTPRI00 */
	  { IRQ0, IRQ1, IRQ2, IRQ3, IRQ4, IRQ5, IRQ6, IRQ7 } },
};

static struct intc_desc intc_desc __initdata = {
	.name = "dp10",
	.hw = INTC_HW_DESC(vectors, NULL, mask_registers, prio_registers,
			   NULL, NULL),
};

void __init plat_irq_setup(void)
{
	register_intc_controller(&intc_desc);
}
