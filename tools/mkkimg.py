#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""vmlinux.bin に DP6 ローダ用の kimg ヘッダ(256 バイト)を付ける。欄は include/dp10/boot.h の struct kimg_header と同じ。"""
import struct
import sys

KIMG_MAGIC = b"DP6KIMG1"
KIMG_VERSION = 1
KIMG_HEADER_BYTES = 0x100
CMDLINE_MAX_CHARS = 220  # include/dp10/boot.h の KIMG_CMDLINE_MAX_CHARS と同じ。221 文字目以降は、ローダが黙って切る
HEADER_FIELDS = ">IIIIII"  # version, size, dst, entry, zero_page, body_sum


def main():
    if len(sys.argv) != 7:
        sys.exit("usage: mkkimg.py vmlinux.bin dst_phys entry_p1 zero_page_phys cmdline out.kimg")
    binf, dst, entry, zp, cmd, out = sys.argv[1:]
    body = open(binf, "rb").read()
    cmdb = cmd.encode("ascii")
    if len(cmdb) > CMDLINE_MAX_CHARS:
        sys.exit("cmdline too long: %d > %d" % (len(cmdb), CMDLINE_MAX_CHARS))
    # 本体を 4 バイトずつ、ビッグエンディアンの 32 bit 語として足す。端数の 4 バイト未満は足さない(ローダの `w + 3 < size` と同じ)
    n = len(body) & ~3
    bsum = sum(struct.unpack(">%dI" % (n // 4), body[:n])) & 0xFFFFFFFF
    if bsum == 0:
        print("warning: 本体の和が 0 なので、ローダは「和なし」と区別できず照合しない", file=sys.stderr)
    hdr = KIMG_MAGIC + struct.pack(HEADER_FIELDS, KIMG_VERSION, len(body), int(dst, 0), int(entry, 0), int(zp, 0), bsum)
    hdr += cmdb + b"\0" * (KIMG_HEADER_BYTES - len(hdr) - len(cmdb))
    open(out, "wb").write(hdr + body)
    print(f"kimg: {len(body)} bytes, dst=0x{int(dst, 0):08X} entry=0x{int(entry, 0):08X} zero_page=0x{int(zp, 0):08X} body_sum=0x{bsum:08X}")


main()
