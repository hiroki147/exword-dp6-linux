#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# DP6 用 Linux のビルド(WSL)。取得物・ソース・生成物は $LX に置き、リポジトリには入れない。
# 直接 `bash linux/build.sh ...` から呼ぶ(make と同じ変数 O、LX を使う)。
# usage: BOARD=dp6|dp10 JOBS=N bash linux/build.sh [toolchain|kernel|kimg|all]   (BOARD の既定は dp6。all が既定)
#   toolchain: Buildroot で sh4aeb + musl のツールチェーンと BusyBox の rootfs(cpio)を作る(初回は 1 時間前後)
#   kernel   : Linux を展開し、overlay と patches を当て、tinyconfig + configs/<BOARD>.fragment でビルドして vmlinux.bin を作る
#   kimg     : vmlinux.bin にローダ用ヘッダを付けて $OUT/<BOARD>kern.bin(dp10 は dp10.kimg)を作る
# 版・取得元・チェックサムは third_party/deps.lock から読む。
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
TOP=$(cd "$HERE/.." && pwd)
O=${O:-$TOP/build}
LX=${LX:-$O/linux}
BOARD=${BOARD:-dp6}
case $BOARD in
    dp6)  KIMG=dp6kern.bin; OVERLAY=$HERE/rootfs-overlay-dp6 ;;
    dp10) KIMG=dp10.kimg;   OVERLAY=$HERE/rootfs-overlay ;;
    *) echo "unknown BOARD: $BOARD (dp6 or dp10)" >&2; exit 2 ;;
esac
# shellcheck source=/dev/null
. "$TOP/third_party/deps.lock"
KVER=$LINUX_VERSION
BRVER=$BUILDROOT_VERSION
SHA256_KERNEL=$LINUX_SHA256
SHA256_BUILDROOT=$BUILDROOT_SHA256
DEFCONFIG=buildroot_${BOARD}_defconfig
FRAGMENT=${BOARD}.fragment
BR_OUT=$LX/out-br
KSRC=$LX/$BOARD/linux
OUT=${OUT:-$LX/out}
JOBS=${JOBS:-$(nproc)}
export PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin   # Windows 側の PATH(空白入り)を持ち込まない
what=${1:-all}

fetch() {
    local url=$1 file=$2 sha256=$3
    [ -f "$LX/$file" ] || (mkdir -p "$LX" && curl -sSfL -o "$LX/$file" "$url")
    echo "$sha256  $LX/$file" | sha256sum -c - || { echo "sha256 mismatch: $LX/$file (delete it and retry)" >&2; exit 1; }
}

do_toolchain() {
    fetch "$BUILDROOT_URL" "buildroot-$BRVER.tar.xz" "$SHA256_BUILDROOT"
    [ -d "$LX/buildroot-$BRVER" ] || tar -C "$LX" -xf "$LX/buildroot-$BRVER.tar.xz"
    cp "$HERE/configs/$DEFCONFIG" "$LX/buildroot-$BRVER/configs/"
    mkdir -p "$BR_OUT"
    make -C "$LX/buildroot-$BRVER" O="$BR_OUT" "$DEFCONFIG"
    # rootfs のオーバーレイ(inittab など)は作業コピーの絶対パスが要るので、ここで足す
    # (再実行しても重複しないよう、この 2 行は毎回消してから書く)
    sed -i '/^BR2_ROOTFS_OVERLAY=/d; /^BR2_ROOTFS_POST_BUILD_SCRIPT=/d; /^BR2_GLOBAL_PATCH_DIR=/d' "$BR_OUT/.config"
    echo "BR2_ROOTFS_OVERLAY=\"$OVERLAY\"" >> "$BR_OUT/.config"
    echo "BR2_GLOBAL_PATCH_DIR=\"$HERE/buildroot-patches\"" >> "$BR_OUT/.config"
    if [ "$BOARD" = dp6 ]; then
        echo "BR2_ROOTFS_POST_BUILD_SCRIPT=\"$HERE/rootfs-dp6-post-build.sh\"" >> "$BR_OUT/.config"
    else
        echo "BR2_ROOTFS_POST_BUILD_SCRIPT=\"\"" >> "$BR_OUT/.config"
    fi
    make -C "$BR_OUT" olddefconfig
    make -C "$BR_OUT" -j"$JOBS"
    mkdir -p "$OUT"
    cp "$BR_OUT/images/rootfs.ext2" "$OUT/rootfs.ext2"
    if [ "$BOARD" = dp6 ]; then
        # The card writes at ~11 KB/s.  An ext4 journal would be replayed on
        # the next boot after an unclean power-off, keeping the card busy
        # while X is starting, so the DP6 rootfs is journal-less (ext2 style).
        e2fsck -fy "$OUT/rootfs.ext2" >/dev/null 2>&1 || true
        tune2fs -O ^has_journal "$OUT/rootfs.ext2" >/dev/null 2>&1 || true
    fi
}

# カーネルに埋め込む小さな initramfs を作る。rootfs 本体は SD に置くので、
# ここには BusyBox と「SD をマウントして switch_root する」init だけを入れる。
make_initramfs() {
    local ir="$OUT/initramfs-root" list="$OUT/initramfs.list" gen="$OUT/gen_init_cpio"
    local busybox="$BR_OUT/target/bin/busybox" libc="$BR_OUT/target/lib/libc.so"
    local interp interp_name
    [ -x "$busybox" ] || { echo "BusyBox が無い: $busybox (toolchain を先に実行)" >&2; exit 1; }
    [ -f "$libc" ] || { echo "musl libc が無い: $libc" >&2; exit 1; }

    rm -rf "$ir"
    mkdir -p "$ir"/bin "$ir"/sbin "$ir"/lib "$ir"/dev "$ir"/proc \
             "$ir"/sys "$ir"/mnt "$ir"/newroot "$ir"/tmp "$ir"/usr/bin "$ir"/usr/sbin
    install -m 0755 "$HERE/initramfs-dp6/init" "$ir/init"
    install -m 0755 "$busybox" "$ir/bin/busybox"
    install -m 0755 "$libc" "$ir/lib/libc.so"
    interp=$(readelf -l "$busybox" 2>/dev/null | sed -n 's/.*Requesting program interpreter: \(.*\)]/\1/p')
    interp_name=${interp##*/}
    [ -n "$interp_name" ] || interp_name=ld-musl-sheb-nofpu.so.1

    gcc -O2 -o "$gen" "$KSRC/usr/gen_init_cpio.c"
    {
        echo "dir /bin 0755 0 0"
        echo "dir /sbin 0755 0 0"
        echo "dir /lib 0755 0 0"
        echo "dir /dev 0755 0 0"
        echo "dir /proc 0755 0 0"
        echo "dir /sys 0755 0 0"
        echo "dir /mnt 0755 0 0"
        echo "dir /newroot 0755 0 0"
        echo "dir /tmp 0755 0 0"
        echo "dir /usr 0755 0 0"
        echo "dir /usr/bin 0755 0 0"
        echo "dir /usr/sbin 0755 0 0"
        echo "nod /dev/console 0600 0 0 c 5 1"
        echo "file /init $ir/init 0755 0 0"
        echo "file /bin/busybox $ir/bin/busybox 0755 0 0"
        echo "file /lib/libc.so $ir/lib/libc.so 0755 0 0"
        echo "slink /lib/$interp_name libc.so 0777 0 0"
    } > "$list"
    "$gen" "$list" > "$OUT/initramfs.cpio"
    ls -l "$OUT/initramfs.cpio"
}

prep_kernel() {
    fetch "$LINUX_URL" "linux-$KVER.tar.xz" "$SHA256_KERNEL"
    rm -rf "$KSRC"
    mkdir -p "$(dirname "$KSRC")"
    tar -C "$(dirname "$KSRC")" -xf "$LX/linux-$KVER.tar.xz"
    mv "$(dirname "$KSRC")/linux-$KVER" "$KSRC"
    cd "$KSRC"
    for p in "$HERE"/patches/*.patch; do patch -p1 -s < "$p"; done
    cp -a "$HERE/overlay/." "$KSRC/"
}

do_kernel() {
    [ -x "$BR_OUT/host/bin/sh4aeb-buildroot-linux-musl-gcc" ] || { echo "toolchain が無い: $BR_OUT(BOARD=$BOARD bash linux/build.sh toolchain を先に実行する。または LX に作成済みの場所を指定する)" >&2; exit 1; }
    [ -d "$KSRC/arch/sh/boards/mach-$BOARD" ] || prep_kernel
    cd "$KSRC"
    # overlay だけは、展開済みのソースへも毎回同期する(開発中の再ビルド)
    cp -a "$HERE/overlay/." "$KSRC/"
    export ARCH=sh CROSS_COMPILE="$BR_OUT/host/bin/sh4aeb-buildroot-linux-musl-"
    mkdir -p "$OUT"
    [ -f "$OUT/rootfs.ext2" ] || cp "$BR_OUT/images/rootfs.ext2" "$OUT/rootfs.ext2"
    make_initramfs
    make O="$OUT/kbuild" tinyconfig
    "$KSRC/scripts/kconfig/merge_config.sh" -m -O "$OUT/kbuild" "$OUT/kbuild/.config" "$HERE/configs/$FRAGMENT" > /dev/null
    echo "CONFIG_INITRAMFS_SOURCE=\"$OUT/initramfs.cpio\"" >> "$OUT/kbuild/.config"
    make O="$OUT/kbuild" olddefconfig
    make O="$OUT/kbuild" -j"$JOBS" vmlinux
    "${CROSS_COMPILE}objcopy" -O binary -R .note -R .comment -S "$OUT/kbuild/vmlinux" "$OUT/vmlinux.bin"
    ls -l "$OUT/vmlinux.bin"
}

do_kimg() {
    # vmlinux.bin(objcopy -O binary)は最初の節 .empty_zero_page(= _text)から始まる。ゼロページはその先頭の 4 KiB。エントリは _stext
    local nm=${BR_OUT}/host/bin/sh4aeb-buildroot-linux-musl-nm
    local text entry text_phys
    text=$($nm "$OUT/kbuild/vmlinux" | awk '$3=="_text"{print "0x"$1}')
    entry=$($nm "$OUT/kbuild/vmlinux" | awk '$3=="_stext"{print "0x"$1}')
    text_phys=$(printf '0x%08x' $(( text & 0x1fffffff )))
    # CPU はファームウェアの 1/3 ではなく 1/2 で起動する（実機で 37.88 BogoMIPS を確認）。
    # 起動ログを出したいときは KCMDLINE="console=tty0 rdinit=/init dp6_iclk=2" を渡す。
    python3 "$TOP/tools/mkkimg.py" "$OUT/vmlinux.bin" "$text_phys" "$entry" "$text_phys" "${KCMDLINE:-console=tty0 rdinit=/init dp6_iclk=2 quiet}" "$OUT/$KIMG"
}

case $what in
    toolchain) do_toolchain ;;
    kernel) do_kernel ;;
    kimg) do_kimg ;;
    all) do_toolchain; do_kernel; do_kimg ;;
    *) echo "usage: $0 [toolchain|kernel|kimg|all]"; exit 2 ;;
esac
