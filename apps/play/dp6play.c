/*
 * dp6play - a small MJPEG + PCM video player for the DP6 frame buffer.
 *
 * The DP6 has no video decoder and no FPU, so it cannot play MP4/H.264 in
 * real time.  This player reads a simple container made by tools/mkdp6v.py:
 * baseline JPEG frames plus the 8 kHz stereo PCM that /dev/dp6audio wants.
 *
 * The file format is documented in apps/play/README.md.  Audio is the clock:
 * while decoding has time to spare the player writes a small amount of audio
 * ahead of the current frame; if decoding falls behind, video frames are
 * skipped so the sound and picture stay together.
 *
 * Keys: space/p pause, q/ESC quit.  A touch anywhere toggles pause.
 */
#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <setjmp.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <jpeglib.h>

#include "fb.h"
#include "input.h"

#define DP6V_MAGIC	"DP6VID1\0"
#define DP6V_HDR_SIZE	64u
#define DP6V_MAX_DIM	2048
#define AUDIO_RATE	8000u
#define AUDIO_CHANNELS	2u
#define AUDIO_LEAD_MS	300	/* how far ahead of the picture to buffer PCM */
#define AUDIO_CHUNK	16384

#ifndef HOST_TEST
#include <linux/input-event-codes.h>
#else
#define KEY_ESC		1
#define KEY_Q		16
#define KEY_P		25
#define KEY_SPACE	57
#define KEY_POWER	116
#define KEY_ENTER	28
#endif

struct video {
	int fd;
	uint64_t file_size;
	uint32_t width, height;
	uint32_t fps_num, fps_den;
	uint32_t audio_rate, audio_channels;
	uint32_t frame_count;
	uint64_t video_offset, audio_offset, audio_bytes, audio_done;
	uint32_t *sizes;
	uint64_t data_offset;
};

static struct fb fb;
static struct input in;

/* --- little-endian helpers (the file is made on a PC) ------------------ */

static uint32_t rd32(const unsigned char *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t rd64(const unsigned char *p)
{
	return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32);
}

static int64_t now_ms(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* --- container -------------------------------------------------------- */

static void video_close(struct video *v)
{
	free(v->sizes);
	if (v->fd >= 0)
		close(v->fd);
	memset(v, 0, sizeof(*v));
	v->fd = -1;
}

static int video_open(struct video *v, const char *path)
{
	unsigned char hdr[DP6V_HDR_SIZE], *tab;
	struct stat st;
	uint64_t sum = 0;
	uint32_t i;

	memset(v, 0, sizeof(*v));
	v->fd = -1;

	v->fd = open(path, O_RDONLY);
	if (v->fd < 0) {
		fprintf(stderr, "dp6play: %s: %s\n", path, strerror(errno));
		return -1;
	}
	if (fstat(v->fd, &st) < 0) {
		perror("dp6play: fstat");
		goto fail;
	}
	v->file_size = (uint64_t)st.st_size;

	if (pread(v->fd, hdr, sizeof(hdr), 0) != (ssize_t)sizeof(hdr)) {
		fprintf(stderr, "dp6play: %s: too short for a DP6VID1 file\n", path);
		goto fail;
	}
	if (memcmp(hdr, DP6V_MAGIC, 8) != 0) {
		fprintf(stderr, "dp6play: %s: not a DP6VID1 file\n", path);
		goto fail;
	}
	if (rd32(hdr + 8) != 1) {
		fprintf(stderr, "dp6play: unsupported version %u\n", rd32(hdr + 8));
		goto fail;
	}
	v->width = rd32(hdr + 12);
	v->height = rd32(hdr + 16);
	v->fps_num = rd32(hdr + 20);
	v->fps_den = rd32(hdr + 24);
	v->audio_rate = rd32(hdr + 28);
	v->audio_channels = rd32(hdr + 32);
	v->frame_count = rd32(hdr + 36);
	v->video_offset = rd64(hdr + 40);
	v->audio_offset = rd64(hdr + 48);
	v->audio_bytes = rd64(hdr + 56);

	if (!v->width || !v->height || v->width > DP6V_MAX_DIM ||
	    v->height > DP6V_MAX_DIM || !v->fps_num || !v->fps_den ||
	    !v->frame_count || !v->audio_rate ||
	    v->audio_channels != AUDIO_CHANNELS) {
		fprintf(stderr, "dp6play: bad header values\n");
		goto fail;
	}
	if (v->audio_offset > v->file_size ||
	    v->audio_bytes > v->file_size - v->audio_offset ||
	    v->video_offset > v->file_size ||
	    (uint64_t)v->frame_count * 4 > v->file_size - v->video_offset) {
		fprintf(stderr, "dp6play: truncated file\n");
		goto fail;
	}

	tab = malloc((size_t)v->frame_count * 4);
	if (!tab) {
		fprintf(stderr, "dp6play: out of memory\n");
		goto fail;
	}
	if (pread(v->fd, tab, (size_t)v->frame_count * 4,
		  (off_t)v->video_offset) != (ssize_t)((uint64_t)v->frame_count * 4)) {
		free(tab);
		fprintf(stderr, "dp6play: cannot read frame table\n");
		goto fail;
	}
	v->sizes = malloc((size_t)v->frame_count * sizeof(*v->sizes));
	if (!v->sizes) {
		free(tab);
		fprintf(stderr, "dp6play: out of memory\n");
		goto fail;
	}
	v->data_offset = v->video_offset + (uint64_t)v->frame_count * 4;
	for (i = 0; i < v->frame_count; i++) {
		uint32_t sz = rd32(tab + i * 4);

		v->sizes[i] = sz;
		if (!sz)
			break;
		sum += sz;
		if (sum > v->file_size - v->data_offset)
			break;
	}
	free(tab);
	if (i != v->frame_count) {
		fprintf(stderr, "dp6play: bad frame table\n");
		goto fail;
	}
	if (v->audio_bytes && v->audio_offset < v->data_offset + sum) {
		fprintf(stderr, "dp6play: audio overlaps video\n");
		goto fail;
	}
	return 0;

fail:
	video_close(v);
	return -1;
}

static uint32_t video_max_frame(const struct video *v)
{
	uint32_t i, m = 0;

	for (i = 0; i < v->frame_count; i++)
		if (v->sizes[i] > m)
			m = v->sizes[i];
	return m;
}

static void video_info(const struct video *v, const char *path)
{
	double fps = (double)v->fps_num / v->fps_den;
	double dur = (double)v->frame_count / fps;
	uint64_t bytes = 0;
	uint32_t i;

	for (i = 0; i < v->frame_count; i++)
		bytes += v->sizes[i];

	printf("%s\n", path);
	printf("  %ux%u, %.3g fps, %u frames, %.1f s\n",
	       v->width, v->height, fps, v->frame_count, dur);
	printf("  video %" PRIu64 " bytes, audio %u Hz %u ch, %" PRIu64 " bytes\n",
	       bytes, v->audio_rate, v->audio_channels, v->audio_bytes);
}

/* --- JPEG -> RGB565 --------------------------------------------------- */

struct jpeg_error_jmp {
	struct jpeg_error_mgr pub;
	jmp_buf jb;
};

static void jpeg_error_exit(j_common_ptr cinfo)
{
	struct jpeg_error_jmp *e = (struct jpeg_error_jmp *)cinfo->err;

	longjmp(e->jb, 1);
}

static JSAMPLE rowbuf[DP6V_MAX_DIM * 3];
static uint16_t linebuf[DP6V_MAX_DIM];
static int xmap[DP6V_MAX_DIM];

/*
 * Keep one decompressor for the whole clip.  jpeg_create_decompress() allocates
 * several hundred KiB of working pools; doing that for every frame shows up as
 * malloc/mmap churn on this small machine.  jpeg_abort_decompress() releases
 * the per-image data but keeps the allocator pools for the next frame.
 */
static struct jpeg_decompress_struct cinfo;
static struct jpeg_error_jmp jerr;
static int jpeg_ready;

static void jpeg_release(void)
{
	if (jpeg_ready) {
		jpeg_destroy_decompress(&cinfo);
		jpeg_ready = 0;
	}
}

static int draw_jpeg(const unsigned char *buf, size_t len, int scale)
{
	uint32_t ow, oh;
	int dw, dh, xoff, yoff, x;
	volatile int sy = 0;
	int dy, xscale;

	if (!jpeg_ready) {
		memset(&cinfo, 0, sizeof(cinfo));
		cinfo.err = jpeg_std_error(&jerr.pub);
		jerr.pub.error_exit = jpeg_error_exit;
		jpeg_create_decompress(&cinfo);
		jpeg_ready = 1;
	}

	if (setjmp(jerr.jb)) {
		jpeg_abort_decompress(&cinfo);
		return -1;
	}

	jpeg_mem_src(&cinfo, (unsigned char *)buf, len);
	if (!jpeg_read_header(&cinfo, TRUE)) {
		jpeg_abort_decompress(&cinfo);
		return -1;
	}
	/* The DP6 has no FPU and its CPU is slow: use the cheap integer IDCT and
	 * plain (non-fancy) 4:2:0 chroma upsampling.  The screen is 528x320, so
	 * the quality difference is invisible next to the speed gain. */
	cinfo.dct_method = JDCT_IFAST;
	cinfo.do_fancy_upsampling = FALSE;
	cinfo.do_block_smoothing = FALSE;
	cinfo.out_color_space = JCS_RGB;
	if (scale > 1) {
		cinfo.scale_num = 1;
		cinfo.scale_denom = scale;
	} else {
		cinfo.scale_num = 1;
		cinfo.scale_denom = 1;
	}
	jpeg_start_decompress(&cinfo);

	ow = cinfo.output_width;
	oh = cinfo.output_height;
	if (!ow || !oh || ow > DP6V_MAX_DIM || oh > DP6V_MAX_DIM) {
		jpeg_abort_decompress(&cinfo);
		return -1;
	}

	/* Fit inside the panel, keeping the aspect ratio, and centre it. */
	if ((uint64_t)ow * (uint64_t)fb.h <= (uint64_t)oh * (uint64_t)fb.w) {
		dh = fb.h;
		dw = (int)((uint64_t)ow * (uint64_t)fb.h / oh);
	} else {
		dw = fb.w;
		dh = (int)((uint64_t)oh * (uint64_t)fb.w / ow);
	}
	if (dw < 1) dw = 1;
	if (dh < 1) dh = 1;
	if (dw > fb.w) dw = fb.w;
	if (dh > fb.h) dh = fb.h;
	xoff = (fb.w - dw) / 2;
	yoff = (fb.h - dh) / 2;

	/* Exact integer upscales (2x for a 264x160 clip) convert each source
	 * pixel once and duplicate it, instead of dividing for every output pixel. */
	xscale = (dw % ow == 0) ? dw / ow : 0;
	if (xscale != 1) {
		if (!xscale)
			for (x = 0; x < dw; x++)
				xmap[x] = (int)((uint64_t)x * ow / dw);
	}

	if (xoff || yoff || dw != fb.w || dh != fb.h)
		fb_fill(&fb, 0, 0, fb.w, fb.h, 0);

	for (dy = 0; dy < dh; dy++) {
		int want = (int)((uint64_t)dy * oh / dh);
		JSAMPROW rp = rowbuf;

		while (sy <= want) {
			if (!jpeg_read_scanlines(&cinfo, &rp, 1)) {
				jpeg_abort_decompress(&cinfo);
				return -1;
			}
			if (sy == want) {
				if (xscale == 1) {
					for (x = 0; x < dw; x++) {
						const JSAMPLE *p = rowbuf + x * 3;
						linebuf[x] = (uint16_t)(((p[0] & 0xf8) << 8) |
									((p[1] & 0xfc) << 3) |
									(p[2] >> 3));
					}
				} else if (xscale > 1) {
					for (x = 0; x < (int)ow; x++) {
						const JSAMPLE *p = rowbuf + x * 3;
						uint16_t c = (uint16_t)(((p[0] & 0xf8) << 8) |
									((p[1] & 0xfc) << 3) |
									(p[2] >> 3));
						int k;

						for (k = 0; k < xscale; k++)
							linebuf[x * xscale + k] = c;
					}
				} else {
					for (x = 0; x < dw; x++) {
						const JSAMPLE *p = rowbuf + xmap[x] * 3;
						linebuf[x] = (uint16_t)(((p[0] & 0xf8) << 8) |
									((p[1] & 0xfc) << 3) |
									(p[2] >> 3));
					}
				}
			}
			sy++;
		}

		if (xoff == 0 && dw == fb.w)
			memcpy(fb.pix + (size_t)(yoff + dy) * fb.stride, linebuf,
			       (size_t)dw * 2);
		else
			memcpy(fb.pix + (size_t)(yoff + dy) * fb.stride + xoff,
			       linebuf, (size_t)dw * 2);
	}

	jpeg_finish_decompress(&cinfo);
	jpeg_abort_decompress(&cinfo);
	return 0;
}

/* --- audio ------------------------------------------------------------ */

static int audio_open(void)
{
	int fd = open("/dev/dp6audio", O_WRONLY);

	return fd;
}

static int audio_write_all(int fd, const void *buf, size_t len)
{
	const unsigned char *p = buf;

	while (len) {
		ssize_t n = write(fd, p, len);

		if (n < 0) {
			if (errno == EINTR)
				continue;
			return -1;
		}
		if (!n)
			break;
		p += n;
		len -= (size_t)n;
	}
	return 0;
}

static void feed_audio(struct video *v, int afd, int64_t elapsed)
{
	static unsigned char buf[AUDIO_CHUNK];
	uint64_t bytes_per_sec = (uint64_t)v->audio_rate * 2 * v->audio_channels;
	uint64_t want;

	if (afd < 0 || !v->audio_bytes || elapsed < 0)
		return;

	want = (uint64_t)(elapsed + AUDIO_LEAD_MS) * bytes_per_sec / 1000;
	if (want > v->audio_bytes)
		want = v->audio_bytes;

	while (v->audio_done < want) {
		uint64_t left = want - v->audio_done;
		size_t n = left < sizeof(buf) ? (size_t)left : sizeof(buf);
		ssize_t r;

		n &= ~3u;
		if (!n)
			break;
		r = pread(v->fd, buf, n, (off_t)(v->audio_offset + v->audio_done));
		if (r <= 0)
			break;
		if (audio_write_all(afd, buf, (size_t)r) < 0)
			break;
		v->audio_done += (uint64_t)r;
	}
}

/* --- on-screen status ------------------------------------------------- */

static void fmt_time(char *out, size_t len, int64_t ms)
{
	int64_t s = ms / 1000;
	int h, m, sec;

	if (s < 0)
		s = 0;
	h = (int)(s / 3600);
	if (h > 99)
		h = 99;
	m = (int)((s / 60) % 60);
	sec = (int)(s % 60);
	snprintf(out, len, "%02d:%02d:%02d", h, m, sec);
}

static void draw_pause(int64_t elapsed)
{
	char now[32], msg[64];

	fmt_time(now, sizeof(now), elapsed);
	snprintf(msg, sizeof(msg), "PAUSE  %s", now);
	fb_fill(&fb, 0, fb.h - 24, fb.w, 24, 0);
	fb_text(&fb, 8, fb.h - 19, msg, RGB565(255, 255, 255));
	fb_present(&fb);
}

/* --- host-side frame dump --------------------------------------------- */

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
}
#endif

/* --- main ------------------------------------------------------------- */

/*
 * Resume after a pause.  During the pause the audio ring keeps draining (and
 * then goes silent), while video stays at the paused frame.  Moving t0 forward
 * by min(paused, lead) lets video catch up to where the sound will resume: if
 * the ring still had audio queued the sound advanced by the pause length; if
 * it drained, the sound stopped AUDIO_LEAD_MS ahead of the paused frame.
 */
static void unpause(int64_t *t0, int64_t pause_start, int has_audio)
{
	int64_t d = now_ms() - pause_start;
	int64_t skip = 0;

	if (has_audio)
		skip = d < AUDIO_LEAD_MS ? d : AUDIO_LEAD_MS;
	*t0 += d - skip;
}

static void usage(FILE *out)
{
	fprintf(out,
		"usage: dp6play [options] FILE.dp6v\n"
		"  -i, --info       print container information and exit\n"
		"  -s, --scale N    decode JPEG at 1/N size (2, 4 or 8)\n"
		"                   (default: auto, 1/2 when wider than 352)\n"
		"  -m, --mute       do not open /dev/dp6audio\n"
		"      --stats      print decode/present time on exit\n");
}

int main(int argc, char **argv)
{
	struct video v;
	const char *path = NULL;
#ifdef HOST_TEST
	const char *host_dir = NULL;
#endif
	int scale = 0, mute = 0, info = 0, stats = 0;
	int afd = -1, quit = 0, paused = 0, last_down = 0;
	int64_t t0, pause_start = 0;
	int64_t frame_ms;
	int64_t read_ms = 0, decode_ms = 0, present_ms = 0;
	uint64_t shown = 0, skipped = 0;
	unsigned char *jpeg;
	uint32_t max_size, i;
	uint64_t vpos;
#ifdef HOST_TEST
	int host_frames = 3, host_index = 0;
#endif
	int argi;

	for (argi = 1; argi < argc; argi++) {
		const char *a = argv[argi];

		if (!strcmp(a, "-i") || !strcmp(a, "--info"))
			info = 1;
		else if (!strcmp(a, "-m") || !strcmp(a, "--mute"))
			mute = 1;
		else if (!strcmp(a, "--stats"))
			stats = 1;
		else if (!strcmp(a, "-s") || !strcmp(a, "--scale")) {
			if (++argi >= argc) {
				usage(stderr);
				return 2;
			}
			scale = atoi(argv[argi]);
			if (scale != 1 && scale != 2 && scale != 4 && scale != 8) {
				fprintf(stderr, "dp6play: --scale must be 1, 2, 4 or 8\n");
				return 2;
			}
		} else if (!strcmp(a, "-h") || !strcmp(a, "--help")) {
			usage(stdout);
			return 0;
#ifdef HOST_TEST
		} else if (!strcmp(a, "--frames") && argi + 1 < argc) {
			host_dir = argv[++argi];
		} else if (!strcmp(a, "--count") && argi + 1 < argc) {
			host_frames = atoi(argv[++argi]);
#endif
		} else if (a[0] == '-') {
			fprintf(stderr, "dp6play: unknown option %s\n", a);
			usage(stderr);
			return 2;
		} else {
			path = a;
		}
	}
	if (!path) {
		usage(stderr);
		return 2;
	}

	if (video_open(&v, path) < 0)
		return 1;
	if (info) {
		video_info(&v, path);
		video_close(&v);
		return 0;
	}
	if (v.audio_rate != AUDIO_RATE || v.audio_channels != AUDIO_CHANNELS)
		fprintf(stderr, "dp6play: warning: audio is %u Hz %u ch; the DP6 output is %u Hz stereo\n",
			v.audio_rate, v.audio_channels, AUDIO_RATE);

	max_size = video_max_frame(&v);
	jpeg = malloc(max_size ? max_size : 1);
	if (!jpeg) {
		fprintf(stderr, "dp6play: out of memory\n");
		video_close(&v);
		return 1;
	}

	if (fb_open(&fb) < 0) {
		fprintf(stderr, "dp6play: cannot open /dev/fb0\n");
		free(jpeg);
		video_close(&v);
		return 1;
	}
	/* Draw straight into the mapped frame buffer: no shadow buffer and no
	 * per-frame memcpy on this RAM-poor machine. */
	fb_enable_direct(&fb);
	input_set_screen(&in, fb.w, fb.h);

	/* Pick a cheap decode size when the caller did not force one.  The
	 * JPEG is decoded at 1/2 size and doubled to the panel, which saves
	 * about 3/4 of the IDCT work on the 528-wide default clips. */
	if (!scale) {
		scale = 1;
		while (v.width / (unsigned)scale > 352 && scale < 8)
			scale *= 2;
	}
	if (stats)
		fprintf(stderr, "dp6play: %ux%u clip, decode at 1/%d\n",
			v.width, v.height, scale);
	if (input_open(&in) < 0)
		fprintf(stderr, "dp6play: no input device; keys/touch disabled\n");

	if (!mute)
		afd = audio_open();
	if (afd < 0)
		fprintf(stderr, "dp6play: no audio device (%s); playing silently\n",
			strerror(errno));

	frame_ms = (int64_t)1000 * v.fps_den / v.fps_num;
	if (frame_ms < 1)
		frame_ms = 1;

#ifdef HOST_TEST
	if (host_dir) {
		char ppath[512];

		vpos = v.data_offset;
		for (i = 0; i < v.frame_count && host_index < host_frames; i++) {
			int64_t t = now_ms();

			if (pread(v.fd, jpeg, v.sizes[i], (off_t)vpos) != (ssize_t)v.sizes[i])
				break;
			vpos += v.sizes[i];
			read_ms += now_ms() - t;
			t = now_ms();
			if (draw_jpeg(jpeg, v.sizes[i], scale) < 0) {
				fprintf(stderr, "dp6play: frame %u decode failed\n", i);
				continue;
			}
			decode_ms += now_ms() - t;
			t = now_ms();
			fb_present(&fb);
			present_ms += now_ms() - t;
			snprintf(ppath, sizeof(ppath), "%s/frame%u.ppm", host_dir, host_index);
			write_ppm(ppath);
			host_index++;
			shown++;
		}
		if (stats)
			fprintf(stderr, "dp6play: %" PRIu64 " frames, read %" PRId64
				" ms, decode %" PRId64 " ms, present %" PRId64 " ms\n",
				shown, read_ms, decode_ms, present_ms);
		jpeg_release();
		if (afd >= 0)
			close(afd);
		input_close(&in);
		fb_close(&fb);
		free(jpeg);
		video_close(&v);
		return 0;
	}
#endif

	t0 = now_ms();
	vpos = v.data_offset;
	i = 0;
	while (i < v.frame_count && !quit) {
		int64_t now = now_ms();
		int64_t target, elapsed;
		int r;

		if (paused) {
			r = input_poll(&in, 100);
			if (in.nfds == 0)
				usleep(100000);
			if (r > 0) {
				int k;

				while ((k = input_take_key(&in)) >= 0) {
					if (k == KEY_ESC || k == KEY_Q || k == KEY_POWER) {
						quit = 1;
					} else if (k == KEY_SPACE || k == KEY_P || k == KEY_ENTER) {
						paused = 0;
						unpause(&t0, pause_start,
							afd >= 0 && v.audio_bytes);
					}
				}
				if (in.down && !last_down) {
					paused = 0;
					unpause(&t0, pause_start,
						afd >= 0 && v.audio_bytes);
				}
				last_down = in.down;
			}
			continue;
		}

		elapsed = now - t0;
		target = t0 + (int64_t)i * 1000 * v.fps_den / v.fps_num;
		feed_audio(&v, afd, elapsed);

		{
			int wait = 0;

			if (now < target)
				wait = target - now > 40 ? 40 : (int)(target - now);
			r = input_poll(&in, wait);
			if (in.nfds == 0 && wait > 0)
				usleep((useconds_t)wait * 1000);
		}
		if (r > 0) {
			int k;

			while ((k = input_take_key(&in)) >= 0) {
				if (k == KEY_ESC || k == KEY_Q || k == KEY_POWER)
					quit = 1;
				else if (k == KEY_SPACE || k == KEY_P || k == KEY_ENTER) {
					paused = 1;
					pause_start = now_ms();
					draw_pause(pause_start - t0);
				}
			}
			if (in.down && !last_down) {
				paused = 1;
				pause_start = now_ms();
				draw_pause(pause_start - t0);
			}
			last_down = in.down;
		}
		if (quit || paused)
			continue;

		if (now < target)
			continue;

		/* Too far behind: drop this frame but keep the audio timeline. */
		if (now - target > frame_ms) {
			vpos += v.sizes[i];
			i++;
			skipped++;
			continue;
		}

		{
			int64_t t = now_ms();

			if (pread(v.fd, jpeg, v.sizes[i], (off_t)vpos) !=
			    (ssize_t)v.sizes[i]) {
				fprintf(stderr, "dp6play: read error at frame %u\n", i);
				break;
			}
			vpos += v.sizes[i];
			read_ms += now_ms() - t;
			t = now_ms();
			if (draw_jpeg(jpeg, v.sizes[i], scale) == 0) {
				decode_ms += now_ms() - t;
				t = now_ms();
				fb_present(&fb);
				present_ms += now_ms() - t;
				shown++;
			} else {
				decode_ms += now_ms() - t;
			}
		}
		i++;
	}

	if (stats)
		fprintf(stderr, "dp6play: shown %" PRIu64 ", skipped %" PRIu64
			", read %" PRId64 " ms, decode %" PRId64
			" ms, present %" PRId64 " ms\n",
			shown, skipped, read_ms, decode_ms, present_ms);
	jpeg_release();
	if (afd >= 0)
		close(afd);	/* dp6_audio drains the last buffered samples */
	input_close(&in);
	fb_close(&fb);
	free(jpeg);
	video_close(&v);
	return 0;
}
