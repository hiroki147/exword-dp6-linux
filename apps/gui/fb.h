/* Minimal framebuffer helpers for the DP6 528x320 RGB565 panel. */
#ifndef DP6_FB_H
#define DP6_FB_H

#include <stdint.h>
#include <stddef.h>

#define FB_W 528
#define FB_H 320

#define RGB565(r, g, b) ((uint16_t)((((r) & 0xf8) << 8) | (((g) & 0xfc) << 3) | (((b) & 0xf8) >> 3)))

struct fb {
	int fd;
	int ttyfd;
	void *screen;		/* mmap of /dev/fb0 (NULL on host) */
	uint16_t *pix;		/* shadow buffer that is drawn into */
	int w, h;
	int stride;		/* pixels, not bytes */
	size_t bytes;
	int host;
	int direct;		/* pix points at the mmap'd screen, no shadow copy */
};

int fb_open(struct fb *fb);
void fb_close(struct fb *fb);
/* Draw straight into the mapped frame buffer (no shadow buffer or memcpy). */
void fb_enable_direct(struct fb *fb);
void fb_present(struct fb *fb);

static inline void fb_pixel(struct fb *fb, int x, int y, uint16_t c)
{
	if ((unsigned)x >= (unsigned)fb->w || (unsigned)y >= (unsigned)fb->h)
		return;
	fb->pix[y * fb->stride + x] = c;
}

void fb_fill(struct fb *fb, int x, int y, int w, int h, uint16_t c);
void fb_hline(struct fb *fb, int x, int y, int w, uint16_t c);
void fb_vline(struct fb *fb, int x, int y, int h, uint16_t c);
void fb_rect(struct fb *fb, int x, int y, int w, int h, uint16_t c);
void fb_frame(struct fb *fb, int x, int y, int w, int h, uint16_t c);
void fb_text(struct fb *fb, int x, int y, const char *s, uint16_t fg);
void fb_text_bg(struct fb *fb, int x, int y, const char *s, uint16_t fg, uint16_t bg);
int fb_text_width(const char *s);
void fb_gradient(struct fb *fb, int x, int y, int w, int h, uint16_t top, uint16_t bottom);

#endif
