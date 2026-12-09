#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""bin2h.py IN OUT VAR: IN を C の配列(VAR と VAR_LEN)として OUT に書く。"""
import sys

src, dst, var = sys.argv[1], sys.argv[2], sys.argv[3]
data = open(src, "rb").read()
with open(dst, "w") as f:
    f.write("/* generated from %s */\n" % src)
    f.write("static const unsigned char %s[] = {\n" % var)
    for i in range(0, len(data), 16):
        f.write("  " + ", ".join("0x%02x" % b for b in data[i:i + 16]) + ",\n")
    f.write("};\n#define %s_LEN %d\n" % (var.upper(), len(data)))
