/* SPDX-License-Identifier: GPL-2.0-only */
/* DP6 Linux loader: reads \\crd0\dp6kern.bin (a DP6KIMG1 image) from the SD card, shows what it
 * found, and on ENTER hands the machine to the boot payload, which starts the kernel. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <graphics/drawing.h>
#include <graphics/color.h>
#include <graphics/text.h>
#include <graphics/lcdc.h>
#include <sh4a/input/keypad.h>
#include <syscalls/syscalls.h>
#include "payload_bin.h"

#define W 528
#define H 320

#define STAGE_P2	0xAC800000u		/* kimg is read here (phys 0x0C800000, 6 MiB) */
#define STAGE_BYTES	0x00600000u
#define PAYLOAD_P2	0xACE00000u		/* boot payload (phys 0x0CE00000) */
#define PARAM_P2	0xACE0F100u
#define KERNEL_LIMIT	0x0C800000u		/* the kernel has to end below the staging area */

#define KIMG_HEADER_BYTES	0x100u
#define KIMG_CMD_OFFSET		0x20u
#define KIMG_CMD_MAX		224u
#define READ_CHUNK		0x8000

extern void dcache_wb_inv(void *addr, int lines);

struct boot_param {
	uint32_t src, dst, size, entry;
	char cmdline[224];
};

static struct font *fnt;
static int ly;
static char msg[8][80];

static void line(const char *s) { render_text(4, ly, (char *)s); ly += fnt->height + 2; }
static void clr(void) {
  set_pen(create_rgb16(0, 0, 0));
  draw_rect(0, 0, W, H);
  set_pen(create_rgb16(255, 255, 255));
  ly = 2;
}

static uint32_t rd32(uint32_t a) { return *(volatile uint32_t *)a; }
static uint32_t be32(const volatile uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }

static const char *paths[] = { "\\\\crd0\\dp6kern.bin" };

static uint32_t kdst, kentry, ksize, ksum;
static char kcmd[KIMG_CMD_MAX + 1];

/* returns 0 on success, else a message in msg[0] */
static int load_kimg(void)
{
  int fd = -1, i;
  uint32_t total, off = 0;
  volatile uint8_t *h = (volatile uint8_t *)STAGE_P2;

  for (i = 0; i < (int)(sizeof(paths) / sizeof(paths[0])) && fd < 0; i++)
    fd = sys_open(paths[i], FILE_RD);
  if (fd < 0) { sprintf(msg[0], "cannot open %s", paths[0]); return -1; }
  total = (uint32_t)sys_get_filesize(fd);
  if (total < KIMG_HEADER_BYTES + 4 || total > STAGE_BYTES) {
    sprintf(msg[0], "bad file size %u", total);
    sys_close(fd);
    return -1;
  }
  while (off < total) {
    uint32_t n = total - off;
    int r;
    if (n > READ_CHUNK) n = READ_CHUNK;
    sys_seek(fd, (int)off, 0);
    r = sys_read(fd, (void *)(STAGE_P2 + off), (int)n);
    if (r <= 0) { sprintf(msg[0], "read failed at %u", off); sys_close(fd); return -1; }
    off += (uint32_t)r;
  }
  sys_close(fd);
  if (memcmp((const void *)h, "DP6KIMG1", 8) != 0) { sprintf(msg[0], "not a DP6KIMG1 image"); return -1; }
  if (be32(h + 8) != 1) { sprintf(msg[0], "unknown kimg version %u", be32(h + 8)); return -1; }
  ksize = be32(h + 12);
  kdst = be32(h + 16);
  kentry = be32(h + 20);
  ksum = be32(h + 28);
  if (ksize + KIMG_HEADER_BYTES != total) { sprintf(msg[0], "size mismatch (%u/%u)", ksize, total); return -1; }
  if (kdst < 0x0C000000u || kdst + ksize > KERNEL_LIMIT) { sprintf(msg[0], "kernel place %08x+%u", kdst, ksize); return -1; }
  if (kentry < 0x80000000u || kentry >= 0xA0000000u) { sprintf(msg[0], "entry %08x not P1", kentry); return -1; }
  if (ksum) {
    uint32_t s = 0, k, n = ksize & ~3u;
    for (k = 0; k < n; k += 4) s += rd32(STAGE_P2 + KIMG_HEADER_BYTES + k);
    if (s != ksum) { sprintf(msg[0], "checksum %08x != %08x", s, ksum); return -1; }
  }
  for (i = 0; i < (int)KIMG_CMD_MAX && h[KIMG_CMD_OFFSET + i]; i++) kcmd[i] = (char)h[KIMG_CMD_OFFSET + i];
  kcmd[i] = 0;
  return 0;
}

static void boot(void)
{
  volatile uint32_t *dst = (volatile uint32_t *)PAYLOAD_P2;
  const uint32_t *src = (const uint32_t *)payload_bin;
  struct boot_param *p = (struct boot_param *)PARAM_P2;
  int n = PAYLOAD_BIN_LEN / 4, i;

  for (i = 0; i < n; i++) dst[i] = src[i];
  for (i = 0; i < n; i++) if (dst[i] != src[i]) return;
  p->src = STAGE_P2 + KIMG_HEADER_BYTES;
  p->dst = 0xA0000000u | kdst;
  p->size = ksize;
  p->entry = kentry;
  memset(p->cmdline, 0, sizeof(p->cmdline));
  strncpy(p->cmdline, kcmd, sizeof(p->cmdline) - 1);
  ((void (*)(void))PAYLOAD_P2)();
}

int main(void)
{
  int rc, pe;
  char b[100];

  fnt = get_font();
  clr();
  line("== DP6 Linux loader v1 ==");
  line("reading \\\\crd0\\dp6kern.bin ...");
  lcdc_copy_vram();
  /* write back and invalidate the cache lines of the staging area and the payload page first */
  dcache_wb_inv((void *)0x8C800000u, (int)(((STAGE_BYTES + 0x10000u) / 32u)));
  rc = load_kimg();
  clr();
  line("== DP6 Linux loader v1 ==");
  if (rc) {
    line("LOAD FAILED:");
    line(msg[0]);
    line("Put dp6kern.bin in the SD card root.");
    line("BACK: exit");
  } else {
    sprintf(b, "kernel %u bytes  sum %08x ok", ksize, ksum); line(b);
    sprintf(b, "place %08x  entry %08x", kdst, kentry); line(b);
    line("cmdline:");
    line(kcmd);
    line("");
    line("ENTER: start Linux (no way back,");
    line("       reboot by battery or power key)");
    line("BACK : exit");
  }
  lcdc_copy_vram();
  keypad_read();
  pe = get_key_state(KEY_ENTER) ? 1 : 0;
  while (1) {
    int e;
    keypad_read();
    if (get_key_state(KEY_POWER) || get_key_state(KEY_BACK)) return -2;
    e = get_key_state(KEY_ENTER) ? 1 : 0;
    if (e && !pe && rc == 0) boot();
    pe = e;
  }
}
