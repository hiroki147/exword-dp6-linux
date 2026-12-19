/* SPDX-License-Identifier: GPL-2.0-only */
/*
 * CASIO EX-word DP6 (XD-D4800) board definitions.
 *
 * The peripherals (INTC, timers, key scanner) are those of the DP10 family. The LCD is not
 * driven by an LCDC: the panel sits on an external bus port, and a DMA channel copies the
 * frame buffer into it. The register layouts below were read from the firmware add-in SDK and
 * checked on the real device.
 */
#ifndef __DP6_H
#define __DP6_H

#include <linux/bits.h>
#include <linux/io.h>
#include <linux/sizes.h>
#include <asm/addrspace.h>

#define DP6_VRAM_PHYS		0x0cf00000UL	/* the last 1 MiB of the 16 MiB RAM */
#define DP6_VRAM_P2		(P2SEG | DP6_VRAM_PHYS)
#define DP6_VRAM_P1		(P1SEG | DP6_VRAM_PHYS)
#define DP6_LCD_W		528
#define DP6_LCD_H		320
#define DP6_VRAM_STRIDE	(DP6_LCD_W * 2)
#define DP6_VRAM_BYTES		(DP6_LCD_W * DP6_LCD_H * 2)
#define DP6_VRAM_RESERVE	ALIGN(DP6_VRAM_BYTES, PAGE_SIZE)

/* Panel on the external bus (area 5): 16 bit data port, RS (data/command) is bit 4 of PDR */
#define DP6_PANEL_DATA		((void __iomem *)0xb4000000UL)
#define DP6_PANEL_PHYS		0x14000000UL
#define DP6_PANEL_PORT		((void __iomem *)0xa405013cUL)
#define DP6_PANEL_PORT_RS	BIT(4)	/* 0: command, 1: data */
/* Sub display: external bus area 6, RS on the same port (ROM 0x76718/0x76742) */
#define DP6_SUB_DATA		((void __iomem *)0xb8000000UL)
#define DP6_SUB_PORT_RS		BIT(2)	/* 0: index, 1: data */
#define DP6_PANEL_PAGE_FIRST	40
/* DMA channel used to copy the frame buffer to the panel (SDK lcdc_copy_vram) */
#define DP6_DMA_SAR		((void __iomem *)0xfe008050UL)
#define DP6_DMA_DAR		((void __iomem *)0xfe008054UL)
#define DP6_DMA_TCR		((void __iomem *)0xfe008058UL)
#define DP6_DMA_CHCR		((void __iomem *)0xfe00805cUL)
#define DP6_DMA_DMAOR		((void __iomem *)0xfe008060UL)
#define DP6_DMA_CHCR_START	0x40101401u
#define DP6_DMA_CHCR_TE		BIT(1)

/* Timers: six channels of 32 bit down counters */
#define DP6_TMR_BASE		0xa44d0030UL
#define DP6_TMR_STRIDE		0x20
#define DP6_TMR_CTRL		0x00
#define DP6_TMR_CTRL_START	BIT(0)
#define DP6_TMR_TCOR		0x04
#define DP6_TMR_TCNT		0x08
#define DP6_TMR_INT		0x0c
#define DP6_TMR_INT_UNIE	BIT(0)
#define DP6_TMR_INT_UNF	BIT(1)	/* write 0 to clear */
#define DP6_TMR_HZ		32768	/* measured against the RTC: exactly 32768 Hz */

#define DP6_INTEVT_TMR0	0x9e0

/*
 * Key scanner: six 16 bit words at +0x00..+0x0a hold the key matrix. In the flag register
 * at +0x14 the low byte is write-1-to-clear and the high byte is plain read/write.
 */
#define DP6_KEY_BASE		0xa44b0000UL

static inline void __iomem *dp6_tmr_reg(unsigned int ch, unsigned int off)
{
	return (void __iomem *)(DP6_TMR_BASE + ch * DP6_TMR_STRIDE + off);
}

void dp6_lcd_refresh(void);
void dp6_lcd_refresh_rows(unsigned int y0, unsigned int y1);
bool dp6_lcd_refresh_async(unsigned int y0, unsigned int y1);
void dp6_lcd_sub_display(bool on);
void dp6_lcd_panel_sleep(void);
void dp6_lcd_panel_wake(void);
void dp6_early_console_init(void);
void dp6_timer_init(void);
/* dp6_touch.c: IIC0 を共有する他デバイス向けの1バイトレジスタ書き込み */
int dp6_iic_write_reg(u8 slave, u8 reg, u8 val);

#endif /* __DP6_H */
