#!/bin/bash
# DP6 用 SD カード操作ツール。デバイスは引数で指定する。
#
#   sudo tools/dp6sd.sh layout  /dev/sdX   # 全消去して p1(FAT32 2GiB) + p2(ext4) を作る
#   sudo tools/dp6sd.sh rootfs  /dev/sdX   # p2 に rootfs を dd、p1 の kernel/予備イメージを更新
#   sudo tools/dp6sd.sh scripts /dev/sdX   # p2 の dp6x / dp6sleep / inittab / tslib などだけ差し替える
#   sudo tools/dp6sd.sh kernel  /dev/sdX   # p1 の dp6kern.bin だけ差し替える
#   sudo tools/dp6sd.sh nojournal /dev/sdX # p2 のジャーナルを無効化（ext2 相当）
#   sudo tools/dp6sd.sh rmlogs  /dev/sdX   # p2 の /root/logs（退避したログ）を削除
#
# /dev/sdX2 のようにパーティションを渡してもよい（同じディスクとして扱う）。
# 確認プロンプトを飛ばすときは FORCE=1 を付ける。
set -euo pipefail

TOP=$(cd "$(dirname "$0")/.." && pwd)
OUT=$TOP/build/linux/out
OVERLAY=$TOP/linux/rootfs-overlay-dp6
TSLIB_DRV=${TSLIB_DRV:-$TOP/build/linux/out-br/target/usr/lib/xorg/modules/input/tslib_drv.so}
KERNEL=${KERNEL:-$OUT/dp6kern.bin}
ROOTFS=${ROOTFS:-$OUT/rootfs.ext2}
BACKUP=${BACKUP:-/tmp/opencode/sdbackup}
P1_SIZE=${P1_SIZE:-2049MiB}

die() { echo "エラー: $*" >&2; exit 1; }
say() { printf '\n=== %s ===\n' "$*"; }

usage() {
	sed -n '2,12p' "$0" | sed 's/^# \{0,1\}//'
	exit 1
}

[ "$(id -u)" = 0 ] || die "sudo で実行してください"

cmd=${1:-}
[ -n "$cmd" ] || usage
[ $# -ge 2 ] || usage
target=$2

[ -b "$target" ] || die "$target はブロックデバイスではありません"

# パーティションを渡されたら、その親ディスクを対象にする。
kind=$(lsblk -dno TYPE "$target" 2>/dev/null | head -n1 || true)
if [ "$kind" = part ]; then
	disk=/dev/$(lsblk -dno PKNAME "$target" | head -n1)
else
	disk=$target
fi
[ -b "$disk" ] || die "$disk が見つかりません"

part_name() {
	case $1 in
	*[0-9]) echo "${1}p$2" ;;
	*) echo "${1}$2" ;;
	esac
}

P1=$(part_name "$disk" 1)
P2=$(part_name "$disk" 2)

# ルートやスワップに使われているディスクは絶対に触らない。
system_disk() {
	local d=$1 src pk
	for src in / /boot /boot/efi /home; do
		src=$(findmnt -no SOURCE "$src" 2>/dev/null) || continue
		case $src in /dev/*) ;; *) continue ;; esac
		pk=$(lsblk -dno PKNAME "$src" 2>/dev/null | head -n1 || true)
		if [ -n "$pk" ] && [ "/dev/$pk" = "$d" ]; then return 0; fi
		if [ "$src" = "$d" ]; then return 0; fi
	done
	for src in $(swapon --noheadings --raw --show=NAME 2>/dev/null); do
		case $src in /dev/*) ;; *) continue ;; esac
		pk=$(lsblk -dno PKNAME "$src" 2>/dev/null | head -n1 || true)
		if [ -n "$pk" ] && [ "/dev/$pk" = "$d" ]; then return 0; fi
	done
	return 1
}

system_disk "$disk" && die "$disk はシステムが使用中です。中止します"

size=$(blockdev --getsize64 "$disk")
model=$(lsblk -dno MODEL "$disk" 2>/dev/null | sed 's/ *$//')
echo "対象ディスク: $disk  ${size} bytes  ${model:-unknown}"
echo "  p1: $P1 (FAT32 ${P1_SIZE})"
echo "  p2: $P2 (ext4, 残り全部)"

umount_disk() {
	umount -R "$disk" 2>/dev/null || true
	udevadm settle 2>/dev/null || true
	if grep -qE "^($disk|$(part_name "$disk" 1)|$(part_name "$disk" 2)) " /proc/mounts; then
		die "$disk がまだマウントされています。アンマウントしてから再実行してください"
	fi
}

confirm() {
	[ "${FORCE:-0}" = 1 ] && return 0
	[ -t 0 ] || die "確認できないため中止しました（FORCE=1 で強行できます）"
	read -r -p "$1 [yes/NO]: " ans
	[ "$ans" = yes ] || die "中止しました"
}

do_layout() {
	[ -d "$BACKUP/CASIO" ] || die "$BACKUP/CASIO がありません（BACKUP=... で指定）"
	[ -f "$KERNEL" ] || die "$KERNEL がありません"
	[ -f "$ROOTFS" ] || die "$ROOTFS がありません"
	confirm "$disk を全消去して作り直します。よろしいですか?"

	umount_disk
	say "パーティション作成"
	wipefs -a "$disk"
	parted -s "$disk" mklabel msdos
	parted -s "$disk" mkpart primary fat32 1MiB "$P1_SIZE"
	parted -s "$disk" set 1 lba on
	parted -s "$disk" mkpart primary ext4 "$P1_SIZE" 100%
	sync
	partprobe "$disk" 2>/dev/null || blockdev --rereadpt "$disk" || true
	udevadm settle 2>/dev/null || true
	sleep 1
	[ -b "$P1" ] && [ -b "$P2" ] || die "パーティションが見えません"

	say "ファイルシステム作成"
	mkfs.vfat -F 32 -n DP6BOOT "$P1"
	mkfs.ext4 -q -L DP6ROOT "$P2"

	say "p1 にローダ用ファイルを復元"
	mnt=$(mktemp -d)
	mount "$P1" "$mnt"
	cp -r "$BACKUP"/. "$mnt"/
	cp "$KERNEL" "$mnt/dp6kern.bin"
	cp "$ROOTFS" "$mnt/rootfs.ext2"
	sync
	umount "$mnt"
	rmdir "$mnt"

	say "p2 に rootfs を書き込み"
	dd if="$ROOTFS" of="$P2" bs=4M conv=fsync status=progress
	sync

	say "完了"
	lsblk -o NAME,SIZE,FSTYPE,LABEL "$disk"
}

do_rootfs() {
	[ -f "$ROOTFS" ] || die "$ROOTFS がありません"
	[ -b "$P2" ] || die "$P2 がありません"
	[ -b "$P1" ] || die "$P1 がありません"
	confirm "$P2 の内容を rootfs イメージで置き換えます。よろしいですか?"

	umount_disk "$P1" "$P2"
	say "p2 に rootfs を書き込み"
	dd if="$ROOTFS" of="$P2" bs=4M conv=fsync status=progress
	sync

	if [ -f "$KERNEL" ]; then
		say "p1 の dp6kern.bin と予備 rootfs.ext2 を更新"
		mnt=$(mktemp -d)
		mount "$P1" "$mnt"
		cp "$KERNEL" "$mnt/dp6kern.bin"
		cp "$ROOTFS" "$mnt/rootfs.ext2"
		sync
		umount "$mnt"
		rmdir "$mnt"
	fi

	say "完了"
	lsblk -o NAME,SIZE,FSTYPE,LABEL "$disk"
}

do_scripts() {
	[ -b "$P2" ] || die "$P2 がありません"
	umount_disk "$P1" "$P2"
	say "p2 の dp6x / dp6sleep / inittab / dp6bootlog / dp6savelogs / dp6clk / xorg.conf / tslib ドライバを差し替え"
	mnt=$(mktemp -d)
	mount "$P2" "$mnt"
	cp "$OVERLAY/usr/bin/dp6x" "$mnt/usr/bin/dp6x"
	cp "$TOP/apps/sleep/dp6sleep" "$mnt/usr/bin/dp6sleep"
	cp "$OVERLAY/etc/inittab" "$mnt/etc/inittab"
	cp "$OVERLAY/usr/bin/dp6bootlog" "$mnt/usr/bin/dp6bootlog"
	cp "$OVERLAY/usr/bin/dp6savelogs" "$mnt/usr/bin/dp6savelogs"
	cp "$OVERLAY/usr/bin/dp6clk" "$mnt/usr/bin/dp6clk"
	chmod 0755 "$mnt/usr/bin/dp6x" "$mnt/usr/bin/dp6sleep" \
		"$mnt/usr/bin/dp6bootlog" "$mnt/usr/bin/dp6savelogs" "$mnt/usr/bin/dp6clk"
	cp "$OVERLAY/etc/X11/xorg.conf" "$mnt/etc/X11/xorg.conf"
	if [ -f "$TSLIB_DRV" ]; then
		mkdir -p "$mnt/usr/lib/xorg/modules/input"
		cp "$TSLIB_DRV" "$mnt/usr/lib/xorg/modules/input/tslib_drv.so"
		chmod 0644 "$mnt/usr/lib/xorg/modules/input/tslib_drv.so"
	else
		echo "警告: $TSLIB_DRV が無いためタッチドライバは更新しません" >&2
	fi
	sync
	grep -nE 'bootlog|dp6sleep' "$mnt/etc/inittab" || true
	ls -l "$mnt/usr/bin/dp6x" "$mnt/usr/bin/dp6sleep" \
		"$mnt/usr/bin/dp6bootlog" "$mnt/usr/bin/dp6savelogs" "$mnt/usr/bin/dp6clk" \
		"$mnt/etc/inittab" "$mnt/etc/X11/xorg.conf" \
		"$mnt/usr/lib/xorg/modules/input/tslib_drv.so" 2>&1
	umount "$mnt"
	rmdir "$mnt"
	echo "OK"
}

do_nojournal() {
	[ -b "$P2" ] || die "$P2 がありません"
	umount_disk
	say "p2 のジャーナルを無効化（書き込み後のリプレイをなくす）"
	e2fsck -fy "$P2" || true
	tune2fs -O ^has_journal "$P2"
	dumpe2fs -h "$P2" 2>/dev/null | grep -i "Filesystem features" || true
	echo "OK"
}

do_rmlogs() {
	[ -b "$P2" ] || die "$P2 がありません"
	umount_disk
	say "p2 の /root/logs を削除"
	mnt=$(mktemp -d)
	mount "$P2" "$mnt"
	rm -rf "$mnt/root/logs"
	sync
	umount "$mnt"
	rmdir "$mnt"
	echo "OK"
}

do_kernel() {
	[ -f "$KERNEL" ] || die "$KERNEL がありません"
	[ -b "$P1" ] || die "$P1 がありません"
	umount_disk
	say "p1 に dp6kern.bin を書き込み"
	mnt=$(mktemp -d)
	mount "$P1" "$mnt"
	cp "$KERNEL" "$mnt/dp6kern.bin"
	sync
	sha256sum "$mnt/dp6kern.bin"
	umount "$mnt"
	rmdir "$mnt"
	echo "OK"
}

case $cmd in
layout) do_layout ;;
rootfs) do_rootfs ;;
scripts) do_scripts ;;
kernel) do_kernel ;;
nojournal) do_nojournal ;;
rmlogs) do_rmlogs ;;
*) usage ;;
esac
