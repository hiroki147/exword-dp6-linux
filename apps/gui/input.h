/* Tiny evdev reader: touchscreen + keyboard, no libevdev dependency. */
#ifndef DP6_INPUT_H
#define DP6_INPUT_H

#include <stdint.h>

#define INPUT_MAX_FDS 8
#define INPUT_MAX_KEYS 64

struct input {
	int fds[INPUT_MAX_FDS];
	int nfds;
	int touch_fd;		/* index into fds, or -1 */
	int x, y;		/* scaled to screen coordinates */
	int down;
	int minx, maxx, miny, maxy;
	int keys[INPUT_MAX_KEYS];
	int nkeys;
	int changed;
};

int input_open(struct input *in);
void input_close(struct input *in);
/* returns 1 if touch/key state may have changed, 0 on timeout, -1 on error */
int input_poll(struct input *in, int timeout_ms);
int input_take_key(struct input *in);

/* helpers used by the host test harness */
void input_set_screen(struct input *in, int w, int h);

#endif
