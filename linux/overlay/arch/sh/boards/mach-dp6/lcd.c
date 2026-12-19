// SPDX-License-Identifier: GPL-2.0-only
/*
 * CASIO EX-word DP6 LCD refresh.
 *
 * The panel has its own memory and is not scanned from the frame buffer, so each update sends
 * a window and then copies the pixels inside it with one DMA transfer. A transfer is a
 * rectangle of whole rows, which is enough for the frame buffer driver (text lines, cursor,
 * X damage) and lets a small update avoid pushing the whole 337,920 byte frame through the
 * slow external bus.
 *
 * The panel hangs on an external bus port: a 16 bit write to the data port is a command or a
 * data word depending on bit 4 of the port register (0: command, 1: data). The commands are
 * the usual 0x2A (column range), 0x2B (page range) and 0x2C (memory write). The panel shows
 * the 320 lines at pages 40..359. The sequence follows the firmware SDK's lcdc_set_window()
 * and lcdc_copy_vram().
 *
 * The DMA transfer count is in 16 pixel units: the SDK programs
 * (width * height) >> 4 for a window of width * height pixels. Using the byte count here
 * (twice as large) makes the DMA write past the window and corrupts the display.
 *
 * Only these registers are written; the panel power-up is left to the firmware. The DMA wait
 * is bounded, so a missing status bit cannot hang the kernel.
 *
 * The DMA transfer itself does not need the CPU. The frame buffer path therefore starts it
 * and returns; if the previous transfer is still running the new frame is skipped and retried
 * later. Only the early console, which has no retry, waits for completion.
 */
#include <linux/bits.h>
#include <linux/delay.h>
#include <linux/io.h>
#include <linux/kernel.h>
#include <linux/spinlock.h>
#include <asm/barrier.h>
#include <asm/cacheflush.h>
#include "dp6.h"

#define WAIT_MAX	2000000u

#define PANEL_CMD_COLUMN_ADDR	0x2a
#define PANEL_CMD_PAGE_ADDR	0x2b
#define PANEL_CMD_MEMORY_WRITE	0x2c
#define PANEL_CMD_SLEEP_IN	0x10
#define PANEL_CMD_SLEEP_OUT	0x11
#define PANEL_CMD_DISPLAY_OFF	0x28
#define PANEL_CMD_DISPLAY_ON	0x29

static DEFINE_RAW_SPINLOCK(dp6_lcd_lock);
static bool dp6_lcd_busy;
static bool dp6_lcd_asleep;	/* panel is in sleep: transfers are dropped */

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

/* Has the transfer started by dp6_lcd_start_locked() finished? */
static bool dp6_lcd_done_locked(void)
{
	if (!dp6_lcd_busy)
		return true;
	if (__raw_readl(DP6_DMA_CHCR) & DP6_DMA_CHCR_TE)
		dp6_lcd_busy = false;
	return !dp6_lcd_busy;
}

/*
 * Start one transfer of rows [y0, y1). Returns 0, or -EBUSY if the previous one is still
 * running.
 */
static int dp6_lcd_start_locked(unsigned int y0, unsigned int y1)
{
	u16 dmaor;
	unsigned int pixels;

	if (!dp6_lcd_done_locked())
		return -EBUSY;

	if (dp6_lcd_asleep)
		return 0;	/* dp6_lcd_panel_wake() redraws the whole frame */
	if (y0 >= DP6_LCD_H)
		return 0;
	if (y1 > DP6_LCD_H)
		y1 = DP6_LCD_H;
	if (y1 <= y0)
		return 0;

	panel_set_range(PANEL_CMD_COLUMN_ADDR, 0, DP6_LCD_W - 1);
	panel_set_range(PANEL_CMD_PAGE_ADDR, DP6_PANEL_PAGE_FIRST + y0,
			DP6_PANEL_PAGE_FIRST + y1 - 1);
	panel_cmd(PANEL_CMD_MEMORY_WRITE);

	pixels = (y1 - y0) * DP6_LCD_W;
	__raw_writel(pixels >> 4, DP6_DMA_TCR);
	__raw_writel(DP6_VRAM_PHYS + y0 * DP6_VRAM_STRIDE, DP6_DMA_SAR);
	__raw_writel(DP6_PANEL_PHYS, DP6_DMA_DAR);
	dmaor = __raw_readw(DP6_DMA_DMAOR);
	__raw_writew(dmaor & ~1u, DP6_DMA_DMAOR);		/* DME off while programming */
	__raw_writel(DP6_DMA_CHCR_START, DP6_DMA_CHCR);
	__raw_writew(__raw_readw(DP6_DMA_DMAOR) | 1u, DP6_DMA_DMAOR);
	dp6_lcd_busy = true;
	return 0;
}

static void dp6_lcd_wait_locked(void)
{
	unsigned int n;

	for (n = WAIT_MAX; n; n--)
		if (__raw_readl(DP6_DMA_CHCR) & DP6_DMA_CHCR_TE)
			break;
	dp6_lcd_busy = false;
}

/**
 * dp6_lcd_refresh_async() - start a transfer of rows [y0, y1) without waiting
 *
 * The caller has to write back the data cache for these rows first, because the DMA reads
 * RAM. Returns true if the transfer was started. If the previous transfer has not finished
 * yet nothing is done and the caller can retry later.
 *
 * Context: Any.
 */
bool dp6_lcd_refresh_async(unsigned int y0, unsigned int y1)
{
	unsigned long flags;
	int ret;

	raw_spin_lock_irqsave(&dp6_lcd_lock, flags);
	ret = dp6_lcd_start_locked(y0, y1);
	raw_spin_unlock_irqrestore(&dp6_lcd_lock, flags);
	return ret == 0;
}

/**
 * dp6_lcd_refresh_wait() - send rows [y0, y1) and wait for the DMA to finish
 *
 * Used by the early console, which has no later chance to redraw, and by panic paths.
 * Context: Any, including oops and panic. Calls are serialised by a raw spinlock, which is
 *          skipped while an oops is in progress.
 */
static void dp6_lcd_refresh_wait(unsigned int y0, unsigned int y1)
{
	unsigned long flags;
	bool bypass = oops_in_progress;

	if (bypass)
		local_irq_save(flags);
	else
		raw_spin_lock_irqsave(&dp6_lcd_lock, flags);

	/* If an asynchronous transfer is running, let it finish first. */
	while (dp6_lcd_start_locked(y0, y1) == -EBUSY)
		dp6_lcd_wait_locked();
	if (dp6_lcd_busy)
		dp6_lcd_wait_locked();

	if (bypass)
		local_irq_restore(flags);
	else
		raw_spin_unlock_irqrestore(&dp6_lcd_lock, flags);
}

/* Send the whole frame buffer to the panel and wait. */
void dp6_lcd_refresh(void)
{
	dp6_lcd_refresh_wait(0, DP6_LCD_H);
}

/* Send rows [y0, y1) to the panel and wait. */
void dp6_lcd_refresh_rows(unsigned int y0, unsigned int y1)
{
	dp6_lcd_refresh_wait(y0, y1);
}

/* Sub display: index (low byte only, like the firmware) then a 16-bit value. */
static void sub_write_reg(u8 reg, u16 val)
{
	u8 v = __raw_readb(DP6_PANEL_PORT);

	__raw_writeb(v & ~DP6_SUB_PORT_RS, DP6_PANEL_PORT);
	mb();
	__raw_writew(reg, DP6_SUB_DATA);
	mb();
	v = __raw_readb(DP6_PANEL_PORT);
	__raw_writeb(v | DP6_SUB_PORT_RS, DP6_PANEL_PORT);
	mb();
	__raw_writew(val, DP6_SUB_DATA);
	mb();
}

/**
 * dp6_lcd_sub_display() - show or blank the sub display
 *
 * R07 bit 8 is the base image enable. The firmware's own off path (ROM 0x76a1c) writes 0x0008
 * (or 0 in its other modes) and its on path (0x76c68) writes 0x0108. The panel's power
 * registers are left alone, so the image memory survives and no re-initialisation is needed.
 */
void dp6_lcd_sub_display(bool on)
{
	unsigned long flags;

	raw_spin_lock_irqsave(&dp6_lcd_lock, flags);
	sub_write_reg(0x07, on ? 0x0108 : 0x0008);
	raw_spin_unlock_irqrestore(&dp6_lcd_lock, flags);
}

/* Send one command with the panel lock held. */
static void dp6_lcd_cmd_locked_irq(u16 cmd)
{
	unsigned long flags;

	raw_spin_lock_irqsave(&dp6_lcd_lock, flags);
	panel_cmd(cmd);
	raw_spin_unlock_irqrestore(&dp6_lcd_lock, flags);
}

/**
 * dp6_lcd_panel_sleep() - display off and put the panel into sleep mode
 *
 * Same first steps as the firmware (ROM 0x38ac0: 0x28, 5 ms, 0x10, 120 ms). The firmware then
 * cuts the panel power and reset; that needs a full re-initialisation on wake and is not done
 * here, so the panel keeps its registers and wakes with a plain sleep-out.
 * Context: process (sleeps).
 */
void dp6_lcd_panel_sleep(void)
{
	unsigned long flags;

	raw_spin_lock_irqsave(&dp6_lcd_lock, flags);
	if (dp6_lcd_asleep) {
		raw_spin_unlock_irqrestore(&dp6_lcd_lock, flags);
		return;
	}
	dp6_lcd_asleep = true;		/* no new transfers from now on */
	if (dp6_lcd_busy)
		dp6_lcd_wait_locked();	/* let a running transfer finish */
	panel_cmd(PANEL_CMD_DISPLAY_OFF);
	raw_spin_unlock_irqrestore(&dp6_lcd_lock, flags);
	dp6_lcd_sub_display(false);
	msleep(5);
	dp6_lcd_cmd_locked_irq(PANEL_CMD_SLEEP_IN);
	msleep(120);
}

/**
 * dp6_lcd_panel_wake() - leave sleep mode, redraw the frame buffer, display on
 *
 * Firmware order (ROM 0x39304): 0x11, 120 ms, then 0x29. The frame is sent before 0x29 so the
 * panel memory is current when the display comes back.
 * Context: process (sleeps).
 */
void dp6_lcd_panel_wake(void)
{
	unsigned long flags;

	raw_spin_lock_irqsave(&dp6_lcd_lock, flags);
	if (!dp6_lcd_asleep) {
		raw_spin_unlock_irqrestore(&dp6_lcd_lock, flags);
		return;
	}
	panel_cmd(PANEL_CMD_SLEEP_OUT);
	raw_spin_unlock_irqrestore(&dp6_lcd_lock, flags);
	msleep(120);

	__flush_wback_region((void *)DP6_VRAM_P1, DP6_VRAM_BYTES);
	raw_spin_lock_irqsave(&dp6_lcd_lock, flags);
	dp6_lcd_asleep = false;
	raw_spin_unlock_irqrestore(&dp6_lcd_lock, flags);
	dp6_lcd_refresh();
	dp6_lcd_cmd_locked_irq(PANEL_CMD_DISPLAY_ON);
	dp6_lcd_sub_display(true);
}
