/*
 * dp6sleep: 電源キーで簡易スリープ / 復帰する。
 * 他の全プロセスを SIGSTOP し、パネルをスリープさせる (/sys/devices/platform/dp6-sleep/panel)。
 * このsysfsが無いカーネルでは画面を黒で塗るだけにする。CPU は Linux の idle (sleep 命令) に入る。
 * バックライトは消えない。
 *   使い方: dp6sleep &        (root で実行)
 */
#include <dirent.h>
#include <fcntl.h>
#include <linux/input.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

#define FB_BYTES (528 * 320 * 2)

#define PANEL_SYSFS "/sys/devices/platform/dp6-sleep/panel"

static volatile sig_atomic_t quit;

#define STANDBY_SYSFS "/sys/devices/platform/dp6-sleep/standby"

/* スタンバイに入る。電源キーで復帰するまで戻らない。使えなければ -1 */
static int standby_enter(void)
{
	int fd = open(STANDBY_SYSFS, O_WRONLY);
	ssize_t n;

	if (fd < 0)
		return -1;
	n = write(fd, "1", 1);
	close(fd);
	return n == 1 ? 0 : -1;
}

/* 復帰直後のキー入力 (電源キーの押下と離し) を捨てる */
static void drain_keys(int fd)
{
	struct input_event ev;
	int flags = fcntl(fd, F_GETFL), down = 0, quiet = 0;

	fcntl(fd, F_SETFL, flags | O_NONBLOCK);
	while (quiet < 6 && !quit) {
		while (read(fd, &ev, sizeof(ev)) == sizeof(ev))
			if (ev.type == EV_KEY && ev.code == KEY_POWER)
				down = ev.value ? 1 : 0;
		quiet = down ? 0 : quiet + 1;
		usleep(50000);
	}
	fcntl(fd, F_SETFL, flags);
}

/* パネルを 0:スリープ 1:復帰 にする。sysfsが無ければ -1 */
static int panel_set(int on)
{
	int fd = open(PANEL_SYSFS, O_WRONLY);
	ssize_t n;

	if (fd < 0)
		return -1;
	n = write(fd, on ? "1" : "0", 1);
	close(fd);
	return n == 1 ? 0 : -1;
}
static void on_signal(int s) { (void)s; quit = 1; }

/* KEY_POWER を持つ入力デバイスを探す */
static int open_power_key(void)
{
	char path[64];
	unsigned char bits[KEY_MAX / 8 + 1];
	int i, fd;

	for (i = 0; i < 16; i++) {
		snprintf(path, sizeof(path), "/dev/input/event%d", i);
		fd = open(path, O_RDONLY);
		if (fd < 0)
			continue;
		memset(bits, 0, sizeof(bits));
		if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(bits)), bits) >= 0 &&
		    (bits[KEY_POWER / 8] & (1 << (KEY_POWER % 8))))
			return fd;
		close(fd);
	}
	return -1;
}

/* 電源キーが離されるまで待つ (押して離したら 1) */
static int wait_power(int fd)
{
	struct input_event ev;
	int pressed = 0;

	while (!quit && read(fd, &ev, sizeof(ev)) == sizeof(ev)) {
		if (ev.type != EV_KEY || ev.code != KEY_POWER)
			continue;
		if (ev.value == 1)
			pressed = 1;
		else if (ev.value == 0 && pressed)
			return 1;
	}
	return 0;
}

static void fb_write(const unsigned char *buf)
{
	int fd = open("/dev/fb0", O_WRONLY);
	size_t done = 0;

	if (fd < 0)
		return;
	while (done < FB_BYTES) {
		ssize_t n = write(fd, buf + done, FB_BYTES - done);
		if (n <= 0)
			break;
		done += n;
	}
	close(fd);
}

static void fb_read(unsigned char *buf)
{
	int fd = open("/dev/fb0", O_RDONLY);
	size_t done = 0;

	if (fd < 0)
		return;
	while (done < FB_BYTES) {
		ssize_t n = read(fd, buf + done, FB_BYTES - done);
		if (n <= 0)
			break;
		done += n;
	}
	close(fd);
}

int main(void)
{
	static unsigned char saved[FB_BYTES], black[FB_BYTES];
	struct sigaction sa;
	int fallback = 0;
	int key = open_power_key();

	if (key < 0) {
		fprintf(stderr, "dp6sleep: KEY_POWER のある入力デバイスがない\n");
		return 1;
	}

	/* SA_RESTART なし: 終了シグナルで read を抜ける */
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = on_signal;
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);
	signal(SIGHUP, SIG_IGN);
	signal(SIGTSTP, SIG_IGN);
	mlockall(MCL_CURRENT);

	while (!quit && wait_power(key)) {
		sync();			/* SD の未書き込み分を先に出す */
		ioctl(key, EVIOCGRAB, 1);
		kill(-1, SIGSTOP);	/* init と自分以外を停止 */
		usleep(100000);		/* 停止と画面更新の完了待ち */
		if (standby_enter() == 0) {	/* スタンバイから復帰済み */
			kill(-1, SIGCONT);
			drain_keys(key);
			ioctl(key, EVIOCGRAB, 0);
			continue;
		}
		if (panel_set(0) < 0) {	/* 古いカーネル: 黒塗りで代用 */
			fb_read(saved);
			fb_write(black);
			fallback = 1;
		}

		wait_power(key);

		if (fallback)
			fb_write(saved);
		else
			panel_set(1);
		fallback = 0;
		kill(-1, SIGCONT);
		ioctl(key, EVIOCGRAB, 0);
	}
	return 0;
}
