# SPDX-License-Identifier: GPL-2.0-only
#
# dp6gui: framebuffer + touch demo, no X.
#
#   make            cross-compile ./dp6gui (static, sh4a musl)
#   make host       build ./dp6gui-host for the PC
#   make test       build host binary and render PPM frames into ../../work/gui-frames
#   make clean
#
# Override the toolchain prefix with CROSS=/path/to/sh4aeb-...- if needed.

TOP    := ../..
CROSS  ?= $(TOP)/build/linux/out-br/host/bin/sh4aeb-buildroot-linux-musl-
CC     ?= cc

CFLAGS  := -std=gnu99 -O2 -Wall -Wextra -Wno-unused-parameter
LDFLAGS :=

SRCS := fb.c input.c gui.c main.c
HDRS := fb.h input.h gui.h font8x8.h

all: dp6gui

dp6gui: $(SRCS) $(HDRS)
	$(CROSS)gcc $(CFLAGS) -static -o $@ $(SRCS) $(LDFLAGS)

host: dp6gui-host

dp6gui-host: $(SRCS) $(HDRS)
	$(CC) $(CFLAGS) -DHOST_TEST -o $@ $(SRCS) $(LDFLAGS)

test: dp6gui-host
	mkdir -p $(TOP)/work/gui-frames
	./dp6gui-host --frames $(TOP)/work/gui-frames

clean:
	rm -f dp6gui dp6gui-host

.PHONY: all host test clean
