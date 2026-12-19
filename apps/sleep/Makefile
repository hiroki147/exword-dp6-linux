# SPDX-License-Identifier: GPL-2.0-only
#
# dp6sleep: power-key panel sleep/wake helper for DP6.
#
#   make            cross-compile ./dp6sleep (sh4aeb musl)
#   make host       build ./dp6sleep-host for the PC
#   make clean
#
# Override the toolchain prefix with CROSS=/path/to/sh4aeb-...- if needed.

TOP     := ../..
CROSS   ?= $(TOP)/build/linux/out-br/host/bin/sh4aeb-buildroot-linux-musl-
CC      ?= cc

CFLAGS  := -std=gnu99 -O2 -Wall -Wextra
LDFLAGS :=

all: dp6sleep

dp6sleep: dp6sleep.c
	$(CROSS)gcc $(CFLAGS) -o $@ $< $(LDFLAGS)

host: dp6sleep-host

dp6sleep-host: dp6sleep.c
	$(CC) $(CFLAGS) -o $@ $< $(LDFLAGS)

clean:
	rm -f dp6sleep dp6sleep-host

.PHONY: all host clean
