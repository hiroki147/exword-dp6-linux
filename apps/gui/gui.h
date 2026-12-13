/* A tiny touch-friendly window manager for /dev/fb0. */
#ifndef DP6_GUI_H
#define DP6_GUI_H

#include "fb.h"

#define GUI_TITLE_H 20

enum {
	WIN_TAP_DOWN = 0,
	WIN_TAP_MOVE,
	WIN_TAP_UP,
};

struct win;

typedef void (*win_draw_fn)(struct win *w, struct fb *fb, void *ud);
typedef void (*win_touch_fn)(struct win *w, int x, int y, int phase, void *ud);

struct win {
	int x, y, w, h;
	char title[40];
	uint16_t bg;
	uint16_t title_bg;
	uint16_t title_fg;
	int visible;
	int closable;
	win_draw_fn draw;
	win_touch_fn touch;
	void *ud;
	struct win *next;
};

struct gui {
	struct win *windows;	/* bottom -> top */
	struct win *focus;
	struct win *drag;
	int drag_dx, drag_dy;
	int down;
	int dirty;
};

void gui_init(struct gui *g);
void gui_add(struct gui *g, struct win *w);
void gui_remove(struct gui *g, struct win *w);
void gui_raise(struct gui *g, struct win *w);
void gui_touch(struct gui *g, int x, int y, int down);
void gui_key(struct gui *g, int key);
void gui_render(struct gui *g, struct fb *fb);

int win_content_h(struct win *w);
int win_content_y(struct win *w);
void win_set_title(struct win *w, const char *title);

#endif
