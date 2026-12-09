// SPDX-License-Identifier: GPL-2.0-only
/*
 * CASIO EX-word DP10 LCD refresh.
 *
 * The panel has its own memory and is not scanned from the frame buffer, so each update has
 * to send the window and start a one-shot LCDC transfer (docs/linux/linux-hw-notes.md section
 * 5). The early console and the frame buffer driver both go through dp10_lcd_refresh().
 *
 * Panel words travel through the LCDC data-write window (LDDWD0R). The panel bus is 18 bits
 * wide, so an 8 bit value goes to D8..D1. Each word is flushed by setting LDDWAR_WA.
 *
 * Only LCDC registers are written. The panel and LCDC power-up is left to the firmware. Every
 * wait is bounded, so a missing status bit cannot hang the kernel. Register names follow
 * drivers/gpu/drm/renesas/shmobile/shmob_drm_regs.h.
 *
 * Left out on purpose: the refresh works on the real device without these writes, so they
 * are not made (docs/linux/linux-hw-notes.md section 5.3).
 *  - a zero word at LDDWD0R + 4 after each panel word
 *  - setting LDSM1R bit 0
 *  - LDSA2R, the address of a second plane (a YCbCr format needs it, RGB565 has one plane)
 * Kept on purpose: the page range and the memory write command. A refresh with the column range
 * as its last panel command left the screen unchanged.
 */
#include <linux/bits.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/spinlock.h>
#include "dp10.h"

#define LCDC(o)		((void __iomem *)(DP10_LCDC_BASE + (o)))
#define LDDFR		0x424
#define LDDFR_PKF_RGB16	0x03
#define LDSM1R		0x428
#define LDSM1R_KEEP_MASK_BIT8_CLEARED	0xfeffu
#define LDSM2R		0x42c
#define LDSM2R_OSTRG	BIT(0)
#define LDSA1R		0x430
#define LDMLSR		0x438
#define LDINTR		0x468
#define LDINTR_FE	BIT(10)
#define LDINTR_FS	BIT(2)
#define LDINTR_VES	BIT(0)
#define LDSR		0x46c
#define LDSR_AS		BIT(1)
#define LDCNT2R		0x474
#define LDCNT2R_MD	BIT(3)
#define LDRCR		0x47c
#define LDDWD0R		0x800
#define LDDWAR		0x900
#define LDDWAR_WA	BIT(0)
#define SIDE_B		0x1000

#define PANEL_CMD(i)	(0x10000000u | (u32)(i))
#define PANEL_DAT(v)	(0x11000000u | ((u32)(v) << 1))

#define PANEL_CMD_COLUMN_ADDR	0x54
#define PANEL_CMD_PAGE_ADDR	0x56
#define PANEL_CMD_MEMORY_WRITE	0x58
#define PANEL_PAGE_FIRST	40

#define WAIT_MAX	500000u
#define FLUSH_WAIT_MAX	20000u	/* status wait before a panel word */
#define FLUSH_WAIT_MIN	32u	/* status wait after one has timed out */

static DEFINE_RAW_SPINLOCK(dp10_lcd_lock);
static unsigned long flush_wait_sr, flush_wait_intr;

static inline u32 lcd_r(unsigned int off)
{
	return __raw_readl(LCDC(off));
}

static inline void lcd_w(unsigned int off, u32 val)
{
	__raw_writel(val, LCDC(off));
}

static bool lcd_wait_clear(unsigned int off, u32 mask, unsigned long *max)
{
	unsigned long n = *max;

	while ((lcd_r(off) & mask) && n)
		n--;
	return n != 0;
}

/*
 * Send one word to the panel. The previous transfer has to be finished (LDSR_AS and
 * LDINTR_VES clear) before the next flush.
 */
static void panel_word(u32 w)
{
	lcd_w(LDDWD0R, w);
	if (!lcd_wait_clear(LDSR, LDSR_AS, &flush_wait_sr))
		flush_wait_sr = FLUSH_WAIT_MIN;
	if (!lcd_wait_clear(LDINTR, LDINTR_VES, &flush_wait_intr))
		flush_wait_intr = FLUSH_WAIT_MIN;
	lcd_w(LDDWAR, lcd_r(LDDWAR) | LDDWAR_WA);
}

static void panel_set_range(u8 cmd, u16 first, u16 last)
{
	panel_word(PANEL_CMD(cmd));
	panel_word(PANEL_DAT(first >> 8));
	panel_word(PANEL_DAT(first & 0xff));
	panel_word(PANEL_DAT(last >> 8));
	panel_word(PANEL_DAT(last & 0xff));
}

static void panel_window(void)
{
	panel_set_range(PANEL_CMD_COLUMN_ADDR, 0, DP10_LCD_W - 1);
	panel_set_range(PANEL_CMD_PAGE_ADDR, PANEL_PAGE_FIRST, PANEL_PAGE_FIRST + DP10_LCD_H - 1);
	panel_word(PANEL_CMD(PANEL_CMD_MEMORY_WRITE));
}

/* Only LDSM1R, LDCNT2R and LDINTR keep the bits the firmware set; the rest are overwritten. */
static void lcdc_setup(void)
{
	unsigned int side;
	u32 v;

	lcd_w(LDDFR, LDDFR_PKF_RGB16);
	lcd_w(LDDFR + SIDE_B, LDDFR_PKF_RGB16);
	lcd_w(LDRCR, 0);
	for (side = 0; side <= SIDE_B; side += SIDE_B) {
		lcd_w(LDSA1R + side, DP10_VRAM_PHYS);
		lcd_w(LDMLSR + side, DP10_VRAM_STRIDE);
	}
	v = lcd_r(LDSM1R) & LDSM1R_KEEP_MASK_BIT8_CLEARED;
	lcd_w(LDSM1R, v);
	lcd_w(LDSM1R + SIDE_B, v);
	lcd_w(LDCNT2R, lcd_r(LDCNT2R) & ~LDCNT2R_MD);
	lcd_w(LDINTR, lcd_r(LDINTR) | LDINTR_FE);
}

/**
 * dp10_lcd_refresh() - send the frame buffer to the panel
 *
 * Programs the panel window and the LCDC, starts a one-shot transfer and waits for
 * the end of the frame. The caller has to write back the data cache for the frame
 * buffer first, because the LCDC reads RAM.
 *
 * Context: Any, including oops and panic. Calls are serialised by a raw spinlock,
 *          which is skipped while an oops is in progress.
 */
void dp10_lcd_refresh(void)
{
	unsigned long flags, n;
	bool bypass = oops_in_progress;

	if (bypass)
		local_irq_save(flags);
	else
		raw_spin_lock_irqsave(&dp10_lcd_lock, flags);
	flush_wait_sr = FLUSH_WAIT_MAX;
	flush_wait_intr = FLUSH_WAIT_MAX;

	panel_window();
	lcdc_setup();

	n = WAIT_MAX;
	lcd_wait_clear(LDSM2R, LDSM2R_OSTRG, &n);
	lcd_w(LDSM2R, LDSM2R_OSTRG);
	n = WAIT_MAX;
	while (!(lcd_r(LDINTR) & LDINTR_FS) && n)
		n--;
	lcd_w(LDINTR, LDINTR_FE);
	lcd_w(LDINTR, 0);	/* drops FE too; why two writes is not established */
	if (bypass)
		local_irq_restore(flags);
	else
		raw_spin_unlock_irqrestore(&dp10_lcd_lock, flags);
}
