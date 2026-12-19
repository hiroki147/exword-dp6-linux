# SPDX-License-Identifier: GPL-2.0-only
#
# dp6play: framebuffer video player with DP6 audio (MJPEG + PCM container).
#
#   make            cross-compile ./dp6play (sh4aeb musl, links libjpeg)
#   make host       build ./dp6play-host for the PC (needs libjpeg-dev)
#   make test       decode a few frames from test.dp6v into host-frames/
#   make clean
#
# Requires Buildroot's libjpeg package (BR2_PACKAGE_JPEG=y) to be built first:
#   bash linux/build.sh toolchain   (or make -C build/linux/out-br jpeg)

TOP     := ../..
CROSS   ?= $(TOP)/build/linux/out-br/host/bin/sh4aeb-buildroot-linux-musl-
STAGING ?= $(TOP)/build/linux/out-br/host/sh4aeb-buildroot-linux-musl/sysroot
CC      ?= cc

CFLAGS  := -std=gnu99 -O2 -Wall -Wextra -Wno-unused-parameter -I../gui
LDLIBS  := -ljpeg

SRCS := dp6play.c ../gui/fb.c ../gui/input.c
HDRS := ../gui/fb.h ../gui/input.h ../gui/font8x8.h

all: dp6play

dp6play: $(SRCS) $(HDRS)
	$(CROSS)gcc $(CFLAGS) -I$(STAGING)/usr/include -o $@ $(SRCS) \
		-L$(STAGING)/usr/lib -Wl,-rpath-link,$(STAGING)/usr/lib $(LDLIBS)

host: dp6play-host

dp6play-host: $(SRCS) $(HDRS)
	$(CC) $(CFLAGS) -DHOST_TEST -o $@ $(SRCS) $(LDLIBS)

test: dp6play-host
	mkdir -p $(TOP)/work/play-frames
	./dp6play-host --frames $(TOP)/work/play-frames test.dp6v

clean:
	rm -f dp6play dp6play-host

.PHONY: all host test clean
