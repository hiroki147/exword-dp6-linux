#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# Buildroot post-build: compile the framebuffer GUI with the target toolchain
# and install it into the rootfs. Buildroot provides HOST_DIR and TARGET_DIR.
set -euo pipefail

TOP=$(cd "$(dirname "$0")/.." && pwd)

make -C "$TOP/apps/gui" CROSS="${HOST_DIR}/bin/sh4aeb-buildroot-linux-musl-"
install -D -m 0755 "$TOP/apps/gui/dp6gui" "${TARGET_DIR}/usr/bin/dp6gui"

# dp6play: MJPEG + PCM video player (links the Buildroot libjpeg package)
STAGING="${STAGING_DIR:-${HOST_DIR}/sh4aeb-buildroot-linux-musl/sysroot}"
make -C "$TOP/apps/play" CROSS="${HOST_DIR}/bin/sh4aeb-buildroot-linux-musl-" STAGING="$STAGING"
install -D -m 0755 "$TOP/apps/play/dp6play" "${TARGET_DIR}/usr/bin/dp6play"

# dp6sleep: power-key panel sleep/wake helper
make -C "$TOP/apps/sleep" CROSS="${HOST_DIR}/bin/sh4aeb-buildroot-linux-musl-"
install -D -m 0755 "$TOP/apps/sleep/dp6sleep" "${TARGET_DIR}/usr/bin/dp6sleep"

rm -f "$1/etc/init.d/S10udev"

# オーディオの動作確認用に合成した PCM を生成する (著作権物は含まない)
python3 "$TOP/tools/gen-test-pcm.py" "${TARGET_DIR}/root"
