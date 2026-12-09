#!/bin/bash
# SPDX-License-Identifier: GPL-2.0-only
# 配布物を組み立てる。カーネルとローダを集め、ドキュメント・ライセンス・
# チェックサムを付けて zip にする。git リポジトリなら対応ソースの tar も作る。
#
# usage: VERSION=v0.1.0 [KERNEL=...] [LOADER_DIR=...] bash tools/mkdist.sh
#   KERNEL      既定 build/linux/out/dp6kern.bin
#   LOADER_DIR  KBOOT ディレクトリ。既定 loader/build/ja/KBOOT
set -euo pipefail
TOP=$(cd "$(dirname "$0")/.." && pwd)
NAME=dp6-linux
VERSION=${VERSION:-$(git -C "$TOP" describe --tags --always 2>/dev/null || echo dev)}
KERNEL=${KERNEL:-$TOP/build/linux/out/dp6kern.bin}
LOADER_DIR=${LOADER_DIR:-$TOP/loader/build/ja/KBOOT}
DIST=$TOP/dist
OUT=$DIST/$NAME-$VERSION

[ -f "$KERNEL" ] || { echo "kernel が無い: $KERNEL(先に bash linux/build.sh all)" >&2; exit 1; }
[ -d "$LOADER_DIR" ] || { echo "ローダが無い: $LOADER_DIR(make -C loader dist)" >&2; exit 1; }

rm -rf "$OUT"
mkdir -p "$OUT"
cp "$KERNEL" "$OUT/dp6kern.bin"
cp -a "$LOADER_DIR" "$OUT/KBOOT"
cp "$TOP/README.md" "$TOP/NOTICE.md" "$TOP/LICENSE" "$OUT/"
[ -f "$TOP/BUILDING.txt" ] && cp "$TOP/BUILDING.txt" "$OUT/"
[ -d "$TOP/LICENSES" ] && cp -a "$TOP/LICENSES" "$OUT/"

( cd "$OUT" && sha256sum dp6kern.bin KBOOT/* > sha256sums.txt )

ZIP=$DIST/$NAME-$VERSION.zip
rm -f "$ZIP"
( cd "$DIST" && zip -qr "$(basename "$ZIP")" "$NAME-$VERSION" )

# GPL: 対応ソース。git が無い場合はリポジトリをそのまま固める
if git -C "$TOP" rev-parse --git-dir >/dev/null 2>&1; then
    git -C "$TOP" archive --format=tar.gz --prefix="$NAME-$VERSION-src/" \
        -o "$DIST/$NAME-$VERSION-src.tar.gz" HEAD
    echo "source: $DIST/$NAME-$VERSION-src.tar.gz"
else
    echo "警告: git リポジトリではない。対応ソースを別途用意すること" >&2
fi

echo "release: $ZIP"
ls -l "$OUT"
