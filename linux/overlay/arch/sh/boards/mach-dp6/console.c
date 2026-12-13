// SPDX-License-Identifier: GPL-2.0-only
/*
 * CASIO EX-word DP6 early (boot) console: draws text straight into the frame buffer.
 *
 * It writes through the uncached P2 alias, so it works before paging_init() and needs no cache
 * maintenance. It does not scroll: past the last row the cursor wraps to the top and the next
 * row is cleared in advance. CON_BOOT: it is dropped when fbcon registers.
 *
 * A write() call sends only the rows it touched to the panel. Sending the whole frame for
 * every boot message used to dominate boot time, because each transfer waits for the slow
 * external panel bus.
 */
#include <linux/console.h>
#include <linux/font.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/string.h>
#include "dp6.h"

#define COLS		(DP6_LCD_W / 8)
#define ROWS		(DP6_LCD_H / 8)
#define FG		0xffff
#define BG		0x0000

static const struct font_desc *font;
static unsigned int cur_x, cur_y;
static unsigned int dirty_y0, dirty_y1;

static u16 __iomem *vram(void)
{
	return (u16 __iomem *)DP6_VRAM_P2;
}

/* Remember the scanlines touched by the current write() call. */
static void mark_rows(unsigned int y0, unsigned int y1)
{
	if (y0 < dirty_y0)
		dirty_y0 = y0;
	if (y1 > dirty_y1)
		dirty_y1 = y1;
}

static void clear_row(unsigned int row)
{
	void __iomem *p = vram() + row * 8 * DP6_LCD_W;

	memset_io(p, BG, 8 * DP6_VRAM_STRIDE);
	mark_rows(row * 8, row * 8 + 8);
}

static void draw_char(unsigned int col, unsigned int row, unsigned char ch)
{
	const unsigned char *glyph = (const unsigned char *)font->data + ch * 8;
	u16 __iomem *p = vram() + row * 8 * DP6_LCD_W + col * 8;
	unsigned int y, x;

	for (y = 0; y < 8; y++, p += DP6_LCD_W) {
		unsigned char bits = glyph[y];

		for (x = 0; x < 8; x++)
			__raw_writew((bits & (0x80 >> x)) ? FG : BG, p + x);
	}
	mark_rows(row * 8, row * 8 + 8);
}

static void newline(void)
{
	cur_x = 0;
	cur_y = (cur_y + 1) % ROWS;
	clear_row((cur_y + 1) % ROWS);
}

static void dp6_con_write(struct console *con, const char *s, unsigned int n)
{
	unsigned int i;

	dirty_y0 = DP6_LCD_H;
	dirty_y1 = 0;

	for (i = 0; i < n; i++) {
		unsigned char ch = s[i];

		if (ch == '\n') {
			newline();
		} else if (ch == '\r') {
			cur_x = 0;
		} else {
			if (cur_x >= COLS)
				newline();
			draw_char(cur_x++, cur_y, ch);
		}
	}
	if (dirty_y1 > dirty_y0)
		dp6_lcd_refresh_rows(dirty_y0, dirty_y1);
}

static struct console dp6_boot_console = {
	.name		= "dp6boot",
	.write		= dp6_con_write,
	.flags		= CON_PRINTBUFFER | CON_BOOT,
	.index		= -1,
};

void __init dp6_early_console_init(void)
{
	unsigned int row;

	font = find_font("VGA8x8");
	if (!font)
		return;
	dirty_y0 = DP6_LCD_H;
	dirty_y1 = 0;
	for (row = 0; row < ROWS; row++)
		clear_row(row);
	/* One full transfer so the panel starts from a known blank screen. */
	dp6_lcd_refresh();
	register_console(&dp6_boot_console);
}
