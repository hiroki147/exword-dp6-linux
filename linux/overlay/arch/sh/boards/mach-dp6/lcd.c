// SPDX-License-Identifier: GPL-2.0-only
/*
 * CASIO EX-word DP6 LCD refresh.
 *
 * The panel has its own memory and is not scanned from the frame buffer, so each update sends
 * the window and then copies the whole frame buffer into the panel with one DMA transfer.
 * The early console and the frame buffer driver both go through dp6_lcd_refresh().
 *
 * The panel hangs on an external bus port: a 16 bit write to the data port is a command or a
 * data word depending on bit 4 of the port register (0: command, 1: data). The commands are
 * the usual 0x2A (column range), 0x2B (page range) and 0x2C (memory write). The panel shows
 * the 320 lines at pages 40..359. The sequence follows the firmware SDK's lcdc_copy_vram().
 *
 * Only these registers are written; the panel power-up is left to the firmware. The DMA wait
 * is bounded, so a missing status bit cannot hang the kernel.
 */
#include <linux/bits.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/spinlock.h>
#include <asm/barrier.h>
#include "dp6.h"

#define WAIT_MAX	2000000u

#define PANEL_CMD_COLUMN_ADDR	0x2a
#define PANEL_CMD_PAGE_ADDR	0x2b
#define PANEL_CMD_MEMORY_WRITE	0x2c

static DEFINE_RAW_SPINLOCK(dp6_lcd_lock);

static void panel_cmd(u16 cmd)
{
	u8 v = __raw_readb(DP6_PANEL_PORT);

	__raw_writeb(v & ~DP6_PANEL_PORT_RS, DP6_PANEL_PORT);
	mb();
	__raw_writew(cmd, DP6_PANEL_DATA);
	mb();
	v = __raw_readb(DP6_PANEL_PORT);
	__raw_writeb(v | DP6_PANEL_PORT_RS, DP6_PANEL_PORT);
	mb();
}

static void panel_data(u16 data)
{
	__raw_writew(data, DP6_PANEL_DATA);
	mb();
}

static void panel_set_range(u8 cmd, u16 first, u16 last)
{
	panel_cmd(cmd);
	panel_data(first >> 8);
	panel_data(first & 0xff);
	panel_data(last >> 8);
	panel_data(last & 0xff);
}

/**
 * dp6_lcd_refresh_area() - send rows [y0, y1) of the frame buffer to the panel
 *
 * Programs the panel window for the given rows and copies them with one DMA transfer.
 * Restricting the window keeps small updates (a cursor, a line of text, a menu) from
 * pushing the whole 337,920 byte frame through the slow external bus. The caller has to
 * write back the data cache for the affected rows first, because the DMA reads RAM.
 *
 * Context: Any, including oops and panic. Calls are serialised by a raw spinlock, which is
 *          skipped while an oops is in progress.
 */
void dp6_lcd_refresh_area(unsigned int y0, unsigned int y1)
{
	unsigned long flags;
	bool bypass = oops_in_progress;
	unsigned int n;
	u16 dmaor;
	unsigned int bytes;

	if (y0 >= DP6_LCD_H)
		return;
	if (y1 > DP6_LCD_H)
		y1 = DP6_LCD_H;
	if (y1 <= y0)
		return;
	bytes = (y1 - y0) * DP6_VRAM_STRIDE;

	if (bypass)
		local_irq_save(flags);
	else
		raw_spin_lock_irqsave(&dp6_lcd_lock, flags);

	panel_set_range(PANEL_CMD_COLUMN_ADDR, 0, DP6_LCD_W - 1);
	panel_set_range(PANEL_CMD_PAGE_ADDR, DP6_PANEL_PAGE_FIRST + y0,
			DP6_PANEL_PAGE_FIRST + y1 - 1);
	panel_cmd(PANEL_CMD_MEMORY_WRITE);

	__raw_writel(bytes >> 4, DP6_DMA_TCR);
	__raw_writel(DP6_VRAM_PHYS + y0 * DP6_VRAM_STRIDE, DP6_DMA_SAR);
	__raw_writel(DP6_PANEL_PHYS, DP6_DMA_DAR);
	dmaor = __raw_readw(DP6_DMA_DMAOR);
	__raw_writew(dmaor & ~1u, DP6_DMA_DMAOR);		/* DME off while programming */
	__raw_writel(DP6_DMA_CHCR_START, DP6_DMA_CHCR);
	__raw_writew(__raw_readw(DP6_DMA_DMAOR) | 1u, DP6_DMA_DMAOR);
	for (n = WAIT_MAX; n; n--)
		if (__raw_readl(DP6_DMA_CHCR) & DP6_DMA_CHCR_TE)
			break;

	if (bypass)
		local_irq_restore(flags);
	else
		raw_spin_unlock_irqrestore(&dp6_lcd_lock, flags);
}

void dp6_lcd_refresh(void)
{
	dp6_lcd_refresh_area(0, DP6_LCD_H);
}
