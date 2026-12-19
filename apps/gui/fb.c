#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/mman.h>

#ifndef HOST_TEST
#include <linux/fb.h>
#include <linux/kd.h>
#endif

#include "fb.h"
#include "font8x8.h"

int fb_open(struct fb *fb)
{
	memset(fb, 0, sizeof(*fb));
	fb->fd = -1;
	fb->ttyfd = -1;

#ifdef HOST_TEST
	fb->w = FB_W;
	fb->h = FB_H;
	fb->stride = FB_W;
	fb->bytes = (size_t)FB_W * FB_H * 2;
	fb->pix = calloc(1, fb->bytes);
	fb->host = 1;
	return fb->pix ? 0 : -1;
#else
	struct fb_fix_screeninfo fix;
	struct fb_var_screeninfo var;

	fb->fd = open("/dev/fb0", O_RDWR);
	if (fb->fd < 0)
		return -1;
	if (ioctl(fb->fd, FBIOGET_FSCREENINFO, &fix) < 0 ||
	    ioctl(fb->fd, FBIOGET_VSCREENINFO, &var) < 0)
		goto fail;

	fb->w = var.xres;
	fb->h = var.yres;
	fb->stride = fix.line_length / (var.bits_per_pixel / 8);
	fb->bytes = (size_t)fix.line_length * var.yres;
	fb->screen = mmap(NULL, fb->bytes, PROT_READ | PROT_WRITE, MAP_SHARED, fb->fd, 0);
	if (fb->screen == MAP_FAILED) {
		fb->screen = NULL;
		goto fail;
	}
	/* draw into a shadow buffer and copy the finished frame in one go: the
	 * panel is refreshed by DMA, so painting directly into the visible
	 * buffer shows every intermediate step as flicker. */
	fb->pix = calloc(1, fb->bytes);
	if (!fb->pix)
		goto fail;

	/* stop fbcon from painting over us */
	fb->ttyfd = open("/dev/tty0", O_RDWR);
	if (fb->ttyfd >= 0)
		ioctl(fb->ttyfd, KDSETMODE, KD_GRAPHICS);
	return 0;

fail:
	free(fb->pix);
	fb->pix = NULL;
	if (fb->screen)
		munmap(fb->screen, fb->bytes);
	fb->screen = NULL;
	if (fb->fd >= 0)
		close(fb->fd);
	fb->fd = -1;
	return -1;
#endif
}

void fb_enable_direct(struct fb *fb)
{
	if (!fb->screen || fb->pix == fb->screen)
		return;
	free(fb->pix);
	fb->pix = fb->screen;
	fb->direct = 1;
}

void fb_close(struct fb *fb)
{
#ifndef HOST_TEST
	if (fb->ttyfd >= 0) {
		ioctl(fb->ttyfd, KDSETMODE, KD_TEXT);
		close(fb->ttyfd);
	}
	if (!fb->direct)
		free(fb->pix);
	if (fb->screen)
		munmap(fb->screen, fb->bytes);
	if (fb->fd >= 0)
		close(fb->fd);
#else
	free(fb->pix);
#endif
	memset(fb, 0, sizeof(*fb));
	fb->fd = -1;
	fb->ttyfd = -1;
}

void fb_present(struct fb *fb)
{
	/* Copy the finished shadow frame in one burst, then make sure the
	 * dp6fb driver notices the pages and triggers its DMA refresh. */
#ifndef HOST_TEST
	if (fb->pix && fb->screen) {
		if (!fb->direct)
			memcpy(fb->screen, fb->pix, fb->bytes);
		msync(fb->screen, fb->bytes, MS_ASYNC);
	}
#endif
	(void)fb;
}

void fb_fill(struct fb *fb, int x, int y, int w, int h, uint16_t c)
{
	int yy;

	if (x < 0) { w += x; x = 0; }
	if (y < 0) { h += y; y = 0; }
	if (x + w > fb->w) w = fb->w - x;
	if (y + h > fb->h) h = fb->h - y;
	if (w <= 0 || h <= 0)
		return;
	for (yy = 0; yy < h; yy++) {
		uint16_t *p = fb->pix + (y + yy) * fb->stride + x;
		int i;
		for (i = 0; i < w; i++)
			p[i] = c;
	}
}

void fb_hline(struct fb *fb, int x, int y, int w, uint16_t c)
{
	fb_fill(fb, x, y, w, 1, c);
}

void fb_vline(struct fb *fb, int x, int y, int h, uint16_t c)
{
	fb_fill(fb, x, y, 1, h, c);
}

void fb_rect(struct fb *fb, int x, int y, int w, int h, uint16_t c)
{
	fb_fill(fb, x, y, w, h, c);
}

void fb_frame(struct fb *fb, int x, int y, int w, int h, uint16_t c)
{
	fb_hline(fb, x, y, w, c);
	fb_hline(fb, x, y + h - 1, w, c);
	fb_vline(fb, x, y, h, c);
	fb_vline(fb, x + w - 1, y, h, c);
}

int fb_text_width(const char *s)
{
	return (int)strlen(s) * 8;
}

void fb_text_bg(struct fb *fb, int x, int y, const char *s, uint16_t fg, uint16_t bg)
{
	while (*s) {
		unsigned char ch = (unsigned char)*s++;
		const unsigned char *g = font8x8 + ch * 8;
		int row, col;

		for (row = 0; row < 8; row++) {
			for (col = 0; col < 8; col++)
				fb_pixel(fb, x + col, y + row,
					 (g[row] & (0x80 >> col)) ? fg : bg);
		}
		x += 8;
	}
}

void fb_text(struct fb *fb, int x, int y, const char *s, uint16_t fg)
{
	while (*s) {
		unsigned char ch = (unsigned char)*s++;
		const unsigned char *g = font8x8 + ch * 8;
		int row, col;

		for (row = 0; row < 8; row++) {
			if (!g[row])
				continue;
			for (col = 0; col < 8; col++)
				if (g[row] & (0x80 >> col))
					fb_pixel(fb, x + col, y + row, fg);
		}
		x += 8;
	}
}

/* 8-bit linear interpolation between two RGB565 colours. */
static uint16_t lerp565(uint16_t a, uint16_t b, int t)
{
	int ar = (a >> 11) & 0x1f, ag = (a >> 5) & 0x3f, ab = a & 0x1f;
	int br = (b >> 11) & 0x1f, bg = (b >> 5) & 0x3f, bb = b & 0x1f;
	int r = ar + ((br - ar) * t) / 255;
	int g = ag + ((bg - ag) * t) / 255;
	int bl = ab + ((bb - ab) * t) / 255;

	return (uint16_t)((r << 11) | (g << 5) | bl);
}

void fb_gradient(struct fb *fb, int x, int y, int w, int h, uint16_t top, uint16_t bottom)
{
	int yy;

	for (yy = 0; yy < h; yy++)
		fb_hline(fb, x, y + yy, w, lerp565(top, bottom, h > 1 ? yy * 255 / (h - 1) : 0));
}
