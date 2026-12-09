// SPDX-License-Identifier: GPL-2.0-only
/*
 * CASIO EX-word DP10 frame buffer.
 *
 * The panel needs a one-shot transfer per refresh (see lcd.c), so simplefb is not enough:
 *  - fbcon and write() call the damage hooks, which queue a delayed refresh;
 *  - mmap() users go through fb_deferred_io, whose callback does the same refresh.
 * The frame buffer is accessed through the cached P1 alias so that its pages are normal kernel
 * pages (the P2 alias would break virt_to_page()). A refresh writes back the data cache first,
 * because the LCDC reads RAM.
 */
#include <linux/fb.h>
#include <linux/init.h>
#include <linux/module.h>
#include <linux/workqueue.h>
#include <asm/cacheflush.h>
#include "dp10.h"

#define REFRESH_DELAY	(HZ / 25)

struct dp10fb_par {
	struct delayed_work work;
	u32 palette[16];
};

static struct fb_info *dp10fb_info;

static void dp10fb_refresh(struct fb_info *info)
{
	__flush_wback_region(info->screen_buffer, DP10_VRAM_BYTES);
	dp10_lcd_refresh();
}

static void dp10fb_work(struct work_struct *work)
{
	dp10fb_refresh(dp10fb_info);
}

static void dp10fb_queue(struct fb_info *info)
{
	struct dp10fb_par *par = info->par;

	if (!delayed_work_pending(&par->work))
		schedule_delayed_work(&par->work, REFRESH_DELAY);
}

static void dp10fb_damage_range(struct fb_info *info, off_t off, size_t len)
{
	dp10fb_queue(info);
}

static void dp10fb_damage_area(struct fb_info *info, u32 x, u32 y, u32 w, u32 h)
{
	dp10fb_queue(info);
}

FB_GEN_DEFAULT_DEFERRED_SYSMEM_OPS(dp10fb, dp10fb_damage_range, dp10fb_damage_area)

static int dp10fb_setcolreg(unsigned int regno, unsigned int red, unsigned int green,
			    unsigned int blue, unsigned int transp, struct fb_info *info)
{
	struct dp10fb_par *par = info->par;

	if (regno >= ARRAY_SIZE(par->palette))
		return 1;
	par->palette[regno] = (red & 0xf800) | ((green & 0xfc00) >> 5) | ((blue & 0xf800) >> 11);
	return 0;
}

static const struct fb_ops dp10fb_ops = {
	.owner		= THIS_MODULE,
	FB_DEFAULT_DEFERRED_OPS(dp10fb),
	.fb_setcolreg	= dp10fb_setcolreg,
};

static void dp10fb_deferred_io(struct fb_info *info, struct list_head *pagereflist)
{
	dp10fb_refresh(info);
}

static struct fb_deferred_io dp10fb_defio = {
	.delay		= REFRESH_DELAY,
	.deferred_io	= dp10fb_deferred_io,
};

static const struct fb_fix_screeninfo dp10fb_fix = {
	.id		= "dp10fb",
	.smem_start	= DP10_VRAM_PHYS,
	.smem_len	= DP10_VRAM_BYTES,
	.type		= FB_TYPE_PACKED_PIXELS,
	.visual		= FB_VISUAL_TRUECOLOR,
	.line_length	= DP10_VRAM_STRIDE,
};

static const struct fb_var_screeninfo dp10fb_var = {
	.xres		= DP10_LCD_W,
	.yres		= DP10_LCD_H,
	.xres_virtual	= DP10_LCD_W,
	.yres_virtual	= DP10_LCD_H,
	.bits_per_pixel	= 16,
	.red		= { .offset = 11, .length = 5 },
	.green		= { .offset = 5, .length = 6 },
	.blue		= { .offset = 0, .length = 5 },
	.activate	= FB_ACTIVATE_NOW,
	.height		= -1,
	.width		= -1,
	.vmode		= FB_VMODE_NONINTERLACED,
};

static int __init dp10fb_init(void)
{
	struct fb_info *info;
	struct dp10fb_par *par;
	int ret;

	info = framebuffer_alloc(sizeof(*par), NULL);
	if (!info)
		return -ENOMEM;
	par = info->par;
	INIT_DELAYED_WORK(&par->work, dp10fb_work);

	info->screen_buffer = (void *)DP10_VRAM_P1;
	info->fbops = &dp10fb_ops;
	info->fix = dp10fb_fix;
	info->var = dp10fb_var;
	info->pseudo_palette = par->palette;
	info->flags = FBINFO_VIRTFB;
	info->fbdefio = &dp10fb_defio;

	ret = fb_deferred_io_init(info);
	if (ret)
		goto err_release;
	dp10fb_info = info;
	ret = register_framebuffer(info);
	if (ret < 0)
		goto err_defio;
	dp10fb_refresh(info);
	return 0;

err_defio:
	fb_deferred_io_cleanup(info);
err_release:
	framebuffer_release(info);
	return ret;
}
device_initcall(dp10fb_init);
