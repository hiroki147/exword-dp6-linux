#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <sys/select.h>

#include "input.h"

#ifndef HOST_TEST
#include <linux/input.h>
#endif

static int scr_w = 528, scr_h = 320;

void input_set_screen(struct input *in, int w, int h)
{
	(void)in;
	scr_w = w;
	scr_h = h;
}

#ifdef HOST_TEST

int input_open(struct input *in)
{
	memset(in, 0, sizeof(*in));
	in->touch_fd = -1;
	return 0;
}

void input_close(struct input *in)
{
	(void)in;
}

int input_poll(struct input *in, int timeout_ms)
{
	(void)in;
	(void)timeout_ms;
	return 0;
}

int input_take_key(struct input *in)
{
	(void)in;
	return -1;
}

#else

static int scale(int v, int lo, int hi, int out)
{
	if (hi <= lo)
		return 0;
	if (v < lo)
		v = lo;
	if (v > hi)
		v = hi;
	return (v - lo) * (out - 1) / (hi - lo);
}

int input_open(struct input *in)
{
	char path[32];
	int i;

	memset(in, 0, sizeof(*in));
	in->touch_fd = -1;

	for (i = 0; i < INPUT_MAX_FDS; i++) {
		int fd;
		unsigned long absbits[ABS_MAX / (8 * sizeof(long)) + 1] = { 0 };
		unsigned long keybits[KEY_MAX / (8 * sizeof(long)) + 1] = { 0 };

		snprintf(path, sizeof(path), "/dev/input/event%d", i);
		fd = open(path, O_RDONLY | O_NONBLOCK);
		if (fd < 0)
			continue;
		in->fds[in->nfds] = fd;

		if (ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(absbits)), absbits) >= 0) {
			if (absbits[ABS_X / (8 * sizeof(long))] & (1UL << (ABS_X % (8 * sizeof(long))))) {
				struct input_absinfo ai;
				if (in->touch_fd < 0 &&
				    ioctl(fd, EVIOCGABS(ABS_X), &ai) >= 0) {
					in->touch_fd = in->nfds;
					in->minx = ai.minimum;
					in->maxx = ai.maximum;
					if (ioctl(fd, EVIOCGABS(ABS_Y), &ai) >= 0) {
						in->miny = ai.minimum;
						in->maxy = ai.maximum;
					}
				}
			}
		}
		(void)keybits;
		in->nfds++;
	}
	return in->nfds > 0 ? 0 : -1;
}

void input_close(struct input *in)
{
	int i;
	for (i = 0; i < in->nfds; i++)
		close(in->fds[i]);
	in->nfds = 0;
}

static void handle_event(struct input *in, const struct input_event *ev)
{
	if (ev->type == EV_ABS) {
		if (ev->code == ABS_X || ev->code == ABS_MT_POSITION_X)
			in->x = scale(ev->value, in->minx, in->maxx, scr_w);
		else if (ev->code == ABS_Y || ev->code == ABS_MT_POSITION_Y)
			in->y = scale(ev->value, in->miny, in->maxy, scr_h);
		in->changed = 1;
	} else if (ev->type == EV_KEY) {
		if (ev->code == BTN_TOUCH || ev->code == BTN_LEFT) {
			in->down = ev->value != 0;
			in->changed = 1;
		} else if (in->nkeys < INPUT_MAX_KEYS) {
			in->keys[in->nkeys++] = ev->code;
			in->changed = 1;
		}
	}
}

int input_poll(struct input *in, int timeout_ms)
{
	fd_set rfds;
	struct timeval tv;
	int maxfd = -1, i, r;

	in->changed = 0;
	FD_ZERO(&rfds);
	for (i = 0; i < in->nfds; i++) {
		FD_SET(in->fds[i], &rfds);
		if (in->fds[i] > maxfd)
			maxfd = in->fds[i];
	}
	if (maxfd < 0)
		return 0;

	tv.tv_sec = timeout_ms / 1000;
	tv.tv_usec = (timeout_ms % 1000) * 1000;
	r = select(maxfd + 1, &rfds, NULL, NULL, &tv);
	if (r <= 0)
		return r < 0 ? -1 : 0;

	for (i = 0; i < in->nfds; i++) {
		if (!FD_ISSET(in->fds[i], &rfds))
			continue;
		for (;;) {
			struct input_event ev;
			ssize_t n = read(in->fds[i], &ev, sizeof(ev));
			if (n != (ssize_t)sizeof(ev))
				break;
			handle_event(in, &ev);
		}
	}
	return in->changed ? 1 : 0;
}

int input_take_key(struct input *in)
{
	int k;

	if (!in->nkeys)
		return -1;
	k = in->keys[0];
	memmove(in->keys, in->keys + 1, (--in->nkeys) * sizeof(in->keys[0]));
	return k;
}

#endif
