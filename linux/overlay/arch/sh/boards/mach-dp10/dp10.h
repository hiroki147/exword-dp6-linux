/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * CASIO EX-word DP10 (XD-Y6500; also checked on XD-JTY6030) board definitions.
 *
 * The register layouts below describe how the code drives the hardware. The SoC part number is not
 * confirmed (docs/spec/soc-identification.md).
 */
#ifndef __DP10_H
#define __DP10_H

#include <linux/bits.h>
#include <linux/io.h>
#include <linux/sizes.h>
#include <asm/addrspace.h>

#define DP10_VRAM_PHYS		0x0ca00000UL
#define DP10_VRAM_P2		(P2SEG | DP10_VRAM_PHYS)
#define DP10_VRAM_P1		(P1SEG | DP10_VRAM_PHYS)
#define DP10_LCD_W		528
#define DP10_LCD_H		320
#define DP10_VRAM_STRIDE	(DP10_LCD_W * 2)
#define DP10_VRAM_BYTES		(DP10_LCD_W * DP10_LCD_H * 2)
#define DP10_VRAM_RESERVE	ALIGN(DP10_VRAM_BYTES, PAGE_SIZE)

/* The layout matches the SH7724 LCDC (Linux sh_mobile_lcdc / shmob_drm). Register offsets are in lcd.c. */
#define DP10_LCDC_BASE		0xfe940000UL

/* Timers: six channels of 32 bit down counters */
#define DP10_TMR_BASE		0xa44d0030UL
#define DP10_TMR_STRIDE		0x20
#define DP10_TMR_CTRL		0x00
#define DP10_TMR_CTRL_START	BIT(0)
#define DP10_TMR_TCOR		0x04
#define DP10_TMR_TCNT		0x08
#define DP10_TMR_INT		0x0c
#define DP10_TMR_INT_UNIE	BIT(0)
#define DP10_TMR_INT_UNF	BIT(1)	/* write 0 to clear */
#define DP10_TMR_HZ_ASSUMED	32768

#define DP10_INTEVT_TMR0	0x9e0

/*
 * Key scanner: six 16 bit words at +0x00..+0x0a hold the key matrix. In the flag register
 * at +0x14 the low byte is write-1-to-clear and the high byte is plain read/write.
 */
#define DP10_KEY_BASE		0xa44b0000UL

static inline void __iomem *dp10_tmr_reg(unsigned int ch, unsigned int off)
{
	return (void __iomem *)(DP10_TMR_BASE + ch * DP10_TMR_STRIDE + off);
}

void dp10_lcd_refresh(void);
void dp10_early_console_init(void);
void dp10_timer_init(void);

#endif /* __DP10_H */
