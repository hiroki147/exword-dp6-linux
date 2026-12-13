/*
 * dp6gui - a tiny touch window demo for the DP6 frame buffer.
 *
 * No X, no window manager: this draws straight to /dev/fb0 and turns touch
 * events from /dev/input/event* into window drags and button presses.
 *
 * Keys: TAB/F6 cycle focus, arrows move the focused window, ENTER taps its
 * centre, ESC/POWER quit.  With HOST_TEST the same code renders a few frames
 * to PPM files so the look can be checked on a PC.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include <linux/input-event-codes.h>

#include "fb.h"
#include "gui.h"
#include "input.h"

#define C_DESK_TOP   RGB565(18, 26, 46)
#define C_DESK_BOT   RGB565(6, 10, 20)
#define C_PANEL      RGB565(28, 34, 52)
#define C_PANEL_HI   RGB565(40, 48, 72)
#define C_ACCENT     RGB565(64, 150, 255)
#define C_ACCENT_D   RGB565(28, 74, 150)
#define C_TEXT       RGB565(226, 232, 244)
#define C_TEXT_DIM   RGB565(136, 148, 170)
#define C_OK         RGB565(80, 220, 140)
#define C_WARN       RGB565(255, 176, 64)
#define C_BTN        RGB565(52, 62, 90)
#define C_BTN_HI     RGB565(72, 90, 130)
#define C_BTN_DOWN   RGB565(30, 38, 58)

struct button {
	int x, y, w, h;
	const char *label;
	int id;
};

struct demo {
	int clicks;
	int color;
	int pressed;		/* button currently held, -1 none */
	int penx, peny, pendown;
	int trail_n;
	int trail_x[160], trail_y[160];
};

static struct fb fb;
static struct gui gui;
static struct input in;
static struct demo demo = { .pressed = -1 };

static struct win win_main, win_touch, win_notes;

static const struct button main_buttons[] = {
	{  16, 104, 84, 30, "Click", 0 },
	{ 110, 104, 84, 30, "Spawn", 1 },
	{ 204, 104, 84, 30, "Color", 2 },
};

static void draw_button(struct fb *f, int x, int y, int w, int h,
			const char *label, int down)
{
	uint16_t body = down ? C_BTN_DOWN : C_BTN;
	int tw = fb_text_width(label);

	fb_fill(f, x + 2, y + 2, w, h - 2, RGB565(0, 0, 0));
	fb_fill(f, x, y, w, h, body);
	fb_hline(f, x, y, w, down ? C_BTN_DOWN : C_BTN_HI);
	fb_frame(f, x, y, w, h, down ? C_ACCENT_D : C_PANEL_HI);
	fb_text(f, x + (w - tw) / 2, y + (h - 8) / 2, label,
		down ? C_TEXT_DIM : C_TEXT);
}

static int inside(const struct button *b, int x, int y)
{
	return x >= b->x && x < b->x + b->w && y >= b->y && y < b->y + b->h;
}

#ifndef HOST_TEST
static void insert_trail(int x, int y)
{
	if (demo.trail_n >= (int)(sizeof(demo.trail_x) / sizeof(demo.trail_x[0]))) {
		memmove(demo.trail_x, demo.trail_x + 1,
			(sizeof(demo.trail_x) / sizeof(demo.trail_x[0]) - 1) * sizeof(int));
		memmove(demo.trail_y, demo.trail_y + 1,
			(sizeof(demo.trail_y) / sizeof(demo.trail_y[0]) - 1) * sizeof(int));
		demo.trail_n--;
	}
	demo.trail_x[demo.trail_n] = x;
	demo.trail_y[demo.trail_n] = y;
	demo.trail_n++;
}
#endif

/* ---- window content ---- */

static void main_draw(struct win *w, struct fb *f, void *ud)
{
	struct demo *d = ud;
	int cy = win_content_y(w);
	int i;
	char line[64];

	fb_text(f, w->x + 16, cy + 12, "EX-word DP6 / no X required", C_ACCENT);
	fb_text(f, w->x + 16, cy + 30, "Touch a button, or drag the title bar.", C_TEXT_DIM);

	snprintf(line, sizeof(line), "Clicks: %d", d->clicks);
	fb_text(f, w->x + 16, cy + 56, line, C_TEXT);

	for (i = 0; i < (int)(sizeof(main_buttons) / sizeof(main_buttons[0])); i++) {
		const struct button *b = &main_buttons[i];
		draw_button(f, w->x + b->x, cy + b->y, b->w, b->h, b->label,
			    d->pressed == b->id);
	}
}

static void main_touch(struct win *w, int lx, int ly, int phase, void *ud)
{
	struct demo *d = ud;
	int i;

	for (i = 0; i < (int)(sizeof(main_buttons) / sizeof(main_buttons[0])); i++) {
		const struct button *b = &main_buttons[i];

		if (phase == WIN_TAP_DOWN) {
			if (inside(b, lx, ly)) {
				d->pressed = b->id;
				gui.dirty = 1;
			}
		} else if (phase == WIN_TAP_UP) {
			if (d->pressed == b->id && inside(b, lx, ly)) {
				if (b->id == 0)
					d->clicks++;
				else if (b->id == 1) {
					win_notes.visible = 1;
					gui.focus = &win_notes;
					gui_raise(&gui, &win_notes);
				} else if (b->id == 2)
					d->color = (d->color + 1) % 3;
			}
			if (d->pressed == b->id)
				d->pressed = -1;
			gui.dirty = 1;
		}
	}
}

static void touch_draw(struct win *w, struct fb *f, void *ud)
{
	struct demo *d = ud;
	int cy = win_content_y(w);
	char line[48];

	fb_text(f, w->x + 10, cy + 8, "Touch input", C_ACCENT);
	snprintf(line, sizeof(line), "X: %3d  Y: %3d", d->penx, d->peny);
	fb_text(f, w->x + 10, cy + 26, line, C_TEXT);
	snprintf(line, sizeof(line), "Down: %s", d->pendown ? "yes" : "no");
	fb_text(f, w->x + 10, cy + 42, line, d->pendown ? C_OK : C_TEXT_DIM);

	/* little crosshair plot, relative to the window content box */
	{
		int px = w->x + 10 + d->penx * (w->w - 22) / (FB_W - 1);
		int py = cy + 62 + d->peny * (win_content_h(w) - 72) / (FB_H - 1);
		int x0 = w->x + 10, y0 = cy + 62;
		int pw = w->w - 22, ph = win_content_h(w) - 72;

		fb_frame(f, x0, y0, pw, ph, C_PANEL_HI);
		if (d->pendown) {
			fb_hline(f, px - 5, py, 11, C_OK);
			fb_vline(f, px, py - 5, 11, C_OK);
		} else {
			fb_pixel(f, px, py, C_TEXT_DIM);
		}
	}
}

static void notes_draw(struct win *w, struct fb *f, void *ud)
{
	int cy = win_content_y(w);

	(void)ud;
	fb_text(f, w->x + 12, cy + 10, "This is a second window.", C_TEXT);
	fb_text(f, w->x + 12, cy + 28, "Drag it by its title bar.", C_TEXT_DIM);
	fb_text(f, w->x + 12, cy + 46, "Tap X to close it.", C_TEXT_DIM);
	fb_text(f, w->x + 12, cy + 72, "All drawn by hand on /dev/fb0.", C_ACCENT);
}

/* ---- desktop ---- */

static void draw_desktop(struct fb *f, time_t now)
{
	char clock[32];
	struct tm *tm = localtime(&now);
	int i;

	fb_gradient(f, 0, 0, f->w, f->h, C_DESK_TOP, C_DESK_BOT);

	/* subtle dotted grid */
	for (i = 16; i < f->w; i += 32)
		fb_pixel(f, i, f->h - 20, C_PANEL_HI);
	for (i = 16; i < f->h; i += 32)
		fb_pixel(f, f->w / 2, i, C_PANEL_HI);

	/* top bar */
	fb_fill(f, 0, 0, f->w, 20, C_PANEL);
	fb_hline(f, 0, 20, f->w, C_ACCENT_D);
	fb_text(f, 8, 6, "DP6 GUI", C_ACCENT);
	fb_text(f, f->w - 8 - 8 * 14, 6, "no X / fbdev", C_TEXT_DIM);

	if (tm) {
		snprintf(clock, sizeof(clock), "%02d:%02d:%02d",
			 tm->tm_hour, tm->tm_min, tm->tm_sec);
		fb_text(f, f->w / 2 - 24, 6, clock, C_TEXT);
	}

	/* touch trail */
	for (i = 0; i < demo.trail_n; i++) {
		int age = demo.trail_n - i;
		uint16_t c = age < 8 ? C_OK : (age < 24 ? C_ACCENT : C_ACCENT_D);

		fb_fill(f, demo.trail_x[i] - 1, demo.trail_y[i] - 1, 3, 3, c);
	}
}

/* ---- frame loop ---- */

static void spawn_windows(void)
{
	memset(&win_main, 0, sizeof(win_main));
	win_main.x = 20;
	win_main.y = 44;
	win_main.w = 308;
	win_main.h = 168;
	win_main.bg = C_PANEL;
	win_main.closable = 1;
	win_set_title(&win_main, "DP6 GUI demo");
	win_main.draw = main_draw;
	win_main.touch = main_touch;
	win_main.ud = &demo;

	memset(&win_touch, 0, sizeof(win_touch));
	win_touch.x = 344;
	win_touch.y = 60;
	win_touch.w = 168;
	win_touch.h = 210;
	win_touch.bg = C_PANEL;
	win_touch.closable = 1;
	win_set_title(&win_touch, "Touch");
	win_touch.draw = touch_draw;
	win_touch.ud = &demo;

	memset(&win_notes, 0, sizeof(win_notes));
	win_notes.x = 60;
	win_notes.y = 120;
	win_notes.w = 230;
	win_notes.h = 140;
	win_notes.bg = C_PANEL;
	win_notes.closable = 1;
	win_set_title(&win_notes, "Notes");
	win_notes.draw = notes_draw;
	win_notes.ud = &demo;
	win_notes.visible = 0;

	gui_add(&gui, &win_main);
	gui_add(&gui, &win_touch);
	gui_add(&gui, &win_notes);
	win_notes.visible = 0;
	gui.focus = &win_main;
}

#ifndef HOST_TEST
static void handle_input(int changed)
{
	int key;

	if (!changed)
		return;

	if (in.down) {
		insert_trail(in.x, in.y);
		gui.dirty = 1;
	}
	demo.penx = in.x;
	demo.peny = in.y;
	demo.pendown = in.down;

	while ((key = input_take_key(&in)) >= 0) {
		if (key == KEY_ESC || key == KEY_POWER)
			exit(0);
		gui_key(&gui, key);
	}

	gui_touch(&gui, in.x, in.y, in.down);
}
#endif

#ifdef HOST_TEST
static void write_ppm(const char *path)
{
	FILE *fp = fopen(path, "wb");
	int i, n = fb.w * fb.h;

	if (!fp)
		return;
	fprintf(fp, "P6\n%d %d\n255\n", fb.w, fb.h);
	for (i = 0; i < n; i++) {
		uint16_t c = fb.pix[i];
		unsigned char rgb[3];

		rgb[0] = (unsigned char)(((c >> 11) & 0x1f) * 255 / 31);
		rgb[1] = (unsigned char)(((c >> 5) & 0x3f) * 255 / 63);
		rgb[2] = (unsigned char)((c & 0x1f) * 255 / 31);
		fwrite(rgb, 1, 3, fp);
	}
	fclose(fp);
	printf("wrote %s\n", path);
}

static void host_frames(const char *dir)
{
	char path[512];
	time_t fixed = 1700000000;

	spawn_windows();

	/* frame 0: plain desktop */
	draw_desktop(&fb, fixed);
	gui_render(&gui, &fb);
	snprintf(path, sizeof(path), "%s/frame0.ppm", dir);
	write_ppm(path);

	/* frame 1: pen pressed on the Click button */
	in.x = win_main.x + main_buttons[0].x + 20;
	in.y = win_content_y(&win_main) + main_buttons[0].y + 15;
	in.down = 1;
	gui_touch(&gui, in.x, in.y, 1);
	demo.penx = in.x;
	demo.peny = in.y;
	demo.pendown = 1;
	draw_desktop(&fb, fixed + 1);
	gui_render(&gui, &fb);
	snprintf(path, sizeof(path), "%s/frame1.ppm", dir);
	write_ppm(path);

	/* frame 2: release -> click counted, notes window spawned */
	in.down = 0;
	gui_touch(&gui, in.x, in.y, 0);
	in.x = win_main.x + main_buttons[1].x + 20;
	in.y = win_content_y(&win_main) + main_buttons[1].y + 15;
	gui_touch(&gui, in.x, in.y, 1);
	gui_touch(&gui, in.x, in.y, 0);
	demo.penx = 100;
	demo.peny = 120;
	demo.pendown = 0;
	draw_desktop(&fb, fixed + 2);
	gui_render(&gui, &fb);
	snprintf(path, sizeof(path), "%s/frame2.ppm", dir);
	write_ppm(path);

	/* frame 3: notes window raised and moved a bit */
	win_notes.x = 150;
	win_notes.y = 100;
	gui_raise(&gui, &win_notes);
	gui.focus = &win_notes;
	draw_desktop(&fb, fixed + 3);
	gui_render(&gui, &fb);
	snprintf(path, sizeof(path), "%s/frame3.ppm", dir);
	write_ppm(path);

	gui.dirty = 0;
}
#endif

int main(int argc, char **argv)
{
#ifdef HOST_TEST
	const char *dir = ".";
	int i;

	for (i = 1; i < argc; i++) {
		if (!strncmp(argv[i], "--frames=", 9))
			dir = argv[i] + 9;
		else if (!strcmp(argv[i], "--frames") && i + 1 < argc)
			dir = argv[++i];
	}

	if (fb_open(&fb) < 0) {
		fprintf(stderr, "fb_open failed\n");
		return 1;
	}
	host_frames(dir);
	fb_close(&fb);
	return 0;
#else
	time_t last = 0;

	if (fb_open(&fb) < 0) {
		fprintf(stderr, "dp6gui: open /dev/fb0 failed\n");
		return 1;
	}
	input_set_screen(&in, fb.w, fb.h);
	if (input_open(&in) < 0)
		fprintf(stderr, "dp6gui: no input device, keys/touch disabled\n");

	gui_init(&gui);
	spawn_windows();
	gui.dirty = 1;

	for (;;) {
		int changed = input_poll(&in, 200);
		time_t now = time(NULL);

		if (changed > 0)
			handle_input(1);
		else if (now != last) {
			last = now;
			gui.dirty = 1;
		}
		if (gui.dirty) {
			draw_desktop(&fb, now);
			gui_render(&gui, &fb);
			fb_present(&fb);
		}
	}
#endif
}
