// SPDX-License-Identifier: GPL-2.0-only
/*
 * CASIO EX-word DP6 frame buffer.
 *
 * The panel needs a one-shot transfer per refresh (see lcd.c), so simplefb is not enough:
 *  - fbcon and write() call the damage hooks, which queue a delayed refresh;
 *  - mmap() users go through fb_deferred_io, whose callback does the same refresh.
 * The frame buffer is accessed through the cached P1 alias so that its pages are normal kernel
 * pages (the P2 alias would break virt_to_page()). A refresh writes back the data cache first,
 * because the DMA reads RAM.
 *
 * A refresh only transfers the rows that changed. If a previous DMA transfer is still running
 * the rows stay marked and are tried again after the next delay.
 */
#include <linux/fb.h>
#include <linux/init.h>
#include <linux/module.h>
#include <linux/spinlock.h>
#include <linux/workqueue.h>
#include <asm/cacheflush.h>
#include "dp6.h"

#define REFRESH_DELAY	(HZ / 25)

static bool dp6fb_partial = true;
module_param_named(partial, dp6fb_partial, bool, 0644);
MODULE_PARM_DESC(partial, "Transfer only the rows that changed (0: always send the whole frame)");

struct dp6fb_par {
	struct delayed_work work;
	u32 palette[16];
	spinlock_t lock;	/* protects the dirty row range below */
	unsigned int dirty_y0, dirty_y1;
	bool dirty;
};

static struct fb_info *dp6fb_info;

static void dp6fb_queue(struct fb_info *info);

/* Remember that rows [y0, y1) changed. Coalesced until the refresh runs. */
static void dp6fb_mark(struct fb_info *info, unsigned int y0, unsigned int y1)
{
	struct dp6fb_par *par = info->par;
	unsigned long flags;

	if (y0 >= DP6_LCD_H)
		return;
	if (y1 > DP6_LCD_H)
		y1 = DP6_LCD_H;
	if (y1 <= y0)
		return;

	spin_lock_irqsave(&par->lock, flags);
	if (par->dirty) {
		if (y0 < par->dirty_y0)
			par->dirty_y0 = y0;
		if (y1 > par->dirty_y1)
			par->dirty_y1 = y1;
	} else {
		par->dirty_y0 = y0;
		par->dirty_y1 = y1;
		par->dirty = true;
	}
	spin_unlock_irqrestore(&par->lock, flags);
}

/* Flush the cache for the dirty rows and push exactly those rows to the panel. */
static void dp6fb_refresh(struct fb_info *info)
{
	struct dp6fb_par *par = info->par;
	unsigned int y0, y1;
	unsigned long flags;

	spin_lock_irqsave(&par->lock, flags);
	if (!par->dirty) {
		spin_unlock_irqrestore(&par->lock, flags);
		return;
	}
	y0 = par->dirty_y0;
	y1 = par->dirty_y1;
	par->dirty = false;
	spin_unlock_irqrestore(&par->lock, flags);

	if (!dp6fb_partial) {
		y0 = 0;
		y1 = DP6_LCD_H;
	}

	__flush_wback_region(info->screen_buffer + y0 * DP6_VRAM_STRIDE,
			     (y1 - y0) * DP6_VRAM_STRIDE);
	if (!dp6_lcd_refresh_async(y0, y1)) {
		/* DMA still running: keep the rows and try again later. */
		dp6fb_mark(info, y0, y1);
		dp6fb_queue(info);
	}
}

static void dp6fb_work(struct work_struct *work)
{
	dp6fb_refresh(dp6fb_info);
}

static void dp6fb_queue(struct fb_info *info)
{
	struct dp6fb_par *par = info->par;

	if (!delayed_work_pending(&par->work))
		schedule_delayed_work(&par->work, REFRESH_DELAY);
}

static void dp6fb_damage_range(struct fb_info *info, off_t off, size_t len)
{
	unsigned int y0, y1;

	if (!len)
		return;
	y0 = (unsigned int)off / DP6_VRAM_STRIDE;
	y1 = (unsigned int)(off + len - 1) / DP6_VRAM_STRIDE + 1;
	dp6fb_mark(info, y0, y1);
	dp6fb_queue(info);
}

static void dp6fb_damage_area(struct fb_info *info, u32 x, u32 y, u32 w, u32 h)
{
	dp6fb_mark(info, y, y + h);
	dp6fb_queue(info);
}

FB_GEN_DEFAULT_DEFERRED_SYSMEM_OPS(dp6fb, dp6fb_damage_range, dp6fb_damage_area)

static int dp6fb_setcolreg(unsigned int regno, unsigned int red, unsigned int green,
			    unsigned int blue, unsigned int transp, struct fb_info *info)
{
	struct dp6fb_par *par = info->par;

	if (regno >= ARRAY_SIZE(par->palette))
		return 1;
	par->palette[regno] = (red & 0xf800) | ((green & 0xfc00) >> 5) | ((blue & 0xf800) >> 11);
	return 0;
}

static const struct fb_ops dp6fb_ops = {
	.owner		= THIS_MODULE,
	FB_DEFAULT_DEFERRED_OPS(dp6fb),
	.fb_setcolreg	= dp6fb_setcolreg,
};

static void dp6fb_deferred_io(struct fb_info *info, struct list_head *pagereflist)
{
	struct fb_deferred_io_pageref *pageref;

	list_for_each_entry(pageref, pagereflist, list) {
		unsigned int y0 = (unsigned int)pageref->offset / DP6_VRAM_STRIDE;
		unsigned int y1 = (unsigned int)(pageref->offset + PAGE_SIZE - 1) /
				  DP6_VRAM_STRIDE + 1;

		dp6fb_mark(info, y0, y1);
	}
	dp6fb_refresh(info);
}

static struct fb_deferred_io dp6fb_defio = {
	.delay		= REFRESH_DELAY,
	.deferred_io	= dp6fb_deferred_io,
};

static const struct fb_fix_screeninfo dp6fb_fix = {
	.id		= "dp6fb",
	.smem_start	= DP6_VRAM_PHYS,
	.smem_len	= DP6_VRAM_BYTES,
	.type		= FB_TYPE_PACKED_PIXELS,
	.visual		= FB_VISUAL_TRUECOLOR,
	.line_length	= DP6_VRAM_STRIDE,
};

static const struct fb_var_screeninfo dp6fb_var = {
	.xres		= DP6_LCD_W,
	.yres		= DP6_LCD_H,
	.xres_virtual	= DP6_LCD_W,
	.yres_virtual	= DP6_LCD_H,
	.bits_per_pixel	= 16,
	.red		= { .offset = 11, .length = 5 },
	.green		= { .offset = 5, .length = 6 },
	.blue		= { .offset = 0, .length = 5 },
	.activate	= FB_ACTIVATE_NOW,
	.height		= -1,
	.width		= -1,
	.vmode		= FB_VMODE_NONINTERLACED,
};

static int __init dp6fb_init(void)
{
	struct fb_info *info;
	struct dp6fb_par *par;
	int ret;

	info = framebuffer_alloc(sizeof(*par), NULL);
	if (!info)
		return -ENOMEM;
	par = info->par;
	INIT_DELAYED_WORK(&par->work, dp6fb_work);
	spin_lock_init(&par->lock);

	info->screen_buffer = (void *)DP6_VRAM_P1;
	info->fbops = &dp6fb_ops;
	info->fix = dp6fb_fix;
	info->var = dp6fb_var;
	info->pseudo_palette = par->palette;
	info->flags = FBINFO_VIRTFB;
	info->fbdefio = &dp6fb_defio;

	ret = fb_deferred_io_init(info);
	if (ret)
		goto err_release;
	dp6fb_info = info;
	ret = register_framebuffer(info);
	if (ret < 0)
		goto err_defio;
	dp6fb_mark(info, 0, DP6_LCD_H);
	dp6fb_refresh(info);
	return 0;

err_defio:
	fb_deferred_io_cleanup(info);
err_release:
	framebuffer_release(info);
	return ret;
}
device_initcall(dp6fb_init);
