#include <stdio.h>
#include <string.h>

#include <linux/input-event-codes.h>

#include "gui.h"

#define C_SHADOW 0x0000
#define C_BORDER 0xCE79
#define C_TITLE  0x21C7
#define C_TITLE2 0x1145
#define C_CLOSE  0xE800
#define C_TEXT   0xF7BE

static const uint16_t palette[] = {
	0x21C7, 0x2A69, 0x3B0D, 0x5C12,
	0x7C1F, 0x5C0F, 0x3C0A, 0x2A08,
};

void gui_init(struct gui *g)
{
	memset(g, 0, sizeof(*g));
	g->dirty = 1;
}

int win_content_y(struct win *w)
{
	return w->y + GUI_TITLE_H;
}

int win_content_h(struct win *w)
{
	return w->h - GUI_TITLE_H;
}

void win_set_title(struct win *w, const char *title)
{
	strncpy(w->title, title, sizeof(w->title) - 1);
	w->title[sizeof(w->title) - 1] = 0;
}

void gui_add(struct gui *g, struct win *w)
{
	struct win **p = &g->windows;

	while (*p)
		p = &(*p)->next;
	*p = w;
	w->next = NULL;
	w->visible = 1;
	g->focus = w;
	g->dirty = 1;
}

void gui_remove(struct gui *g, struct win *w)
{
	struct win **p = &g->windows;

	while (*p) {
		if (*p == w) {
			*p = w->next;
			if (g->focus == w)
				g->focus = NULL;
			if (g->drag == w)
				g->drag = NULL;
			g->dirty = 1;
			return;
		}
		p = &(*p)->next;
	}
}

void gui_raise(struct gui *g, struct win *w)
{
	struct win **p = &g->windows;

	while (*p && *p != w)
		p = &(*p)->next;
	if (!*p || !(*p)->next)
		return;		/* not found, or already on top */
	*p = w->next;
	while (*p)
		p = &(*p)->next;
	*p = w;
	w->next = NULL;
	g->dirty = 1;
}

/* topmost visible window containing the point */
static struct win *hit(struct gui *g, int x, int y)
{
	struct win *w, *best = NULL;

	for (w = g->windows; w; w = w->next) {
		if (!w->visible)
			continue;
		if (x >= w->x && x < w->x + w->w &&
		    y >= w->y && y < w->y + w->h)
			best = w;
	}
	return best;
}

static void clamp(struct win *w)
{
	if (w->x < 0) w->x = 0;
	if (w->y < 0) w->y = 0;
	if (w->x + w->w > FB_W) w->x = FB_W - w->w;
	if (w->y + w->h > FB_H) w->y = FB_H - w->h;
}

static int in_close(struct win *w, int lx, int ly)
{
	if (!w->closable)
		return 0;
	return lx >= w->w - GUI_TITLE_H && lx < w->w - 2 &&
	       ly >= 2 && ly < GUI_TITLE_H - 2;
}

void gui_touch(struct gui *g, int x, int y, int down)
{
	struct win *w;
	int lx, ly;

	if (down && !g->down) {
		w = hit(g, x, y);
		if (!w) {
			g->focus = NULL;
			g->dirty = 1;
			g->down = 1;
			return;
		}
		gui_raise(g, w);
		g->focus = w;
		lx = x - w->x;
		ly = y - w->y;
		if (in_close(w, lx, ly)) {
			w->visible = 0;
			g->focus = NULL;
			g->down = 1;
			g->dirty = 1;
			return;
		}
		if (ly < GUI_TITLE_H) {
			g->drag = w;
			g->drag_dx = lx;
			g->drag_dy = ly;
		} else if (w->touch) {
			w->touch(w, lx, ly - GUI_TITLE_H, WIN_TAP_DOWN, w->ud);
		}
		g->dirty = 1;
	} else if (down && g->down) {
		if (g->drag) {
			g->drag->x = x - g->drag_dx;
			g->drag->y = y - g->drag_dy;
			clamp(g->drag);
			g->dirty = 1;
		} else if (g->focus && g->focus->visible && g->focus->touch) {
			w = g->focus;
			lx = x - w->x;
			ly = y - w->y - GUI_TITLE_H;
			w->touch(w, lx, ly, WIN_TAP_MOVE, w->ud);
			g->dirty = 1;
		}
	} else if (!down && g->down) {
		if (g->drag) {
			g->drag = NULL;
			g->dirty = 1;
		} else if (g->focus && g->focus->visible && g->focus->touch) {
			w = g->focus;
			lx = x - w->x;
			ly = y - w->y - GUI_TITLE_H;
			w->touch(w, lx, ly, WIN_TAP_UP, w->ud);
			g->dirty = 1;
		}
	}
	g->down = down;
}

void gui_key(struct gui *g, int key)
{
	struct win *w = g->focus;
	int x, y;

	if (key == KEY_TAB || key == KEY_F6) {
		/* cycle focus bottom-to-top */
		struct win *n = NULL;
		int seen = w == NULL;

		for (n = g->windows; n; n = n->next) {
			if (!n->visible)
				continue;
			if (seen) {
				g->focus = n;
				g->dirty = 1;
				return;
			}
			if (n == w)
				seen = 1;
		}
		for (n = g->windows; n; n = n->next)
			if (n->visible) {
				g->focus = n;
				g->dirty = 1;
				return;
			}
		return;
	}
	if (!w || !w->visible)
		return;

	switch (key) {
	case KEY_UP:    w->y -= 8; break;
	case KEY_DOWN:  w->y += 8; break;
	case KEY_LEFT:  w->x -= 8; break;
	case KEY_RIGHT: w->x += 8; break;
	case KEY_ENTER:
	case KEY_KPENTER:
		/* tap the centre of the content area */
		x = w->w / 2;
		y = GUI_TITLE_H + (w->h - GUI_TITLE_H) / 2;
		if (w->touch) {
			w->touch(w, x, y - GUI_TITLE_H, WIN_TAP_DOWN, w->ud);
			w->touch(w, x, y - GUI_TITLE_H, WIN_TAP_UP, w->ud);
		}
		break;
	case KEY_ESC:
		w->visible = 0;
		g->focus = NULL;
		break;
	default:
		return;
	}
	clamp(w);
	g->dirty = 1;
}

static void draw_close(struct fb *fb, struct win *w)
{
	int x = w->x + w->w - GUI_TITLE_H + 4;
	int y = w->y + 4;

	fb_rect(fb, x - 1, y - 1, 12, 12, C_CLOSE);
	fb_hline(fb, x, y, 10, 0xFFFF);
	fb_hline(fb, x, y + 9, 10, 0xFFFF);
	fb_vline(fb, x, y, 10, 0xFFFF);
	fb_vline(fb, x + 9, y, 10, 0xFFFF);
}

static void draw_window(struct fb *gfb, struct win *w, int idx)
{
	struct fb *fb = gfb;
	uint16_t tbg = w->title_bg ? w->title_bg : palette[idx % 8];

	/* shadow */
	fb_fill(fb, w->x + 4, w->y + 4, w->w, w->h, C_SHADOW);
	/* body */
	fb_fill(fb, w->x, w->y + GUI_TITLE_H, w->w, w->h - GUI_TITLE_H, w->bg);
	/* title */
	fb_gradient(fb, w->x, w->y, w->w, GUI_TITLE_H, tbg, (uint16_t)((tbg >> 1) & 0x7BEF));
	fb_frame(fb, w->x, w->y, w->w, w->h, C_BORDER);
	fb_text(fb, w->x + 5, w->y + 6, w->title, w->title_fg ? w->title_fg : C_TEXT);
	if (w->closable)
		draw_close(fb, w);
	if (w->draw)
		w->draw(w, fb, w->ud);
}

void gui_render(struct gui *g, struct fb *fb)
{
	struct win *w;
	int idx = 0;

	for (w = g->windows; w; w = w->next) {
		if (!w->visible)
			continue;
		draw_window(fb, w, idx++);
	}
	g->dirty = 0;
}
