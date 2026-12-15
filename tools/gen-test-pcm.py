#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Generate the DP6 audio bring-up test tones (8 kHz, S16_LE, stereo).

Used by linux/rootfs-dp6-post-build.sh so the repository does not need to
carry binary .raw blobs (and no third-party/copyrighted audio is shipped).
"""
import math
import os
import struct
import sys

FS = 8000
AMP = 12000


def write_raw(path, frames):
    with open(path, "wb") as f:
        for l, r in frames:
            f.write(struct.pack("<hh", l, r))


def sine(freq, seconds, amp=AMP):
    n = int(FS * seconds)
    for i in range(n):
        v = int(round(amp * math.sin(2.0 * math.pi * freq * i / FS)))
        yield v, v


def stereo(left, right, seconds, amp=AMP):
    n = int(FS * seconds)
    for i in range(n):
        l = int(round(amp * math.sin(2.0 * math.pi * left * i / FS)))
        r = int(round(amp * math.sin(2.0 * math.pi * right * i / FS)))
        yield l, r


def sweep(f0, f1, seconds, amp=AMP):
    n = int(FS * seconds)
    k = math.log(f1 / f0) / seconds
    for i in range(n):
        t = i / FS
        phase = 2.0 * math.pi * f0 * (math.exp(k * t) - 1.0) / k
        v = int(round(amp * math.sin(phase)))
        yield v, v


def main(outdir):
    os.makedirs(outdir, exist_ok=True)
    write_raw(os.path.join(outdir, "tone440.raw"), sine(440, 5.0))
    write_raw(os.path.join(outdir, "stereo440-660.raw"), stereo(440, 660, 5.0))
    write_raw(os.path.join(outdir, "sweep80-3500.raw"), sweep(80, 3500, 10.0))


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: gen-test-pcm.py <rootfs-root-dir>")
    main(sys.argv[1])
