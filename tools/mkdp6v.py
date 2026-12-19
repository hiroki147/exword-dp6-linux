#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-only
"""Convert a normal video into a DP6VID1 file for dp6play.

The DP6 has no H.264 decoder (and no FPU), so video is stored as baseline
JPEG frames (MJPEG) plus raw 8 kHz stereo S16_LE PCM for /dev/dp6audio.

Example:
    tools/mkdp6v.py clip.mp4 -o clip.dp6v --fps 6
    tools/mkdp6v.py clip.mp4 -o clip.dp6v --fps 8 --size 352x208
    tools/mkdp6v.py clip.mp4 -o clip.dp6v --start 00:01:00 --duration 30

Requires ffmpeg and ffprobe on the PC.  The output is little-endian; the file
layout is described in apps/play/README.md.

The default 264x160 frame is decoded at full JPEG size and doubled to 528x320
by dp6play, which is much cheaper on the DP6 CPU than decoding 528x320 JPEGs.
"""
import argparse
import glob
import os
import shutil
import struct
import subprocess
import sys
import tempfile
from fractions import Fraction

MAGIC = b"DP6VID1\0"
HEADER_SIZE = 64
DEFAULT_SIZE = (264, 160)
DEFAULT_RATE = 8000
DEFAULT_CHANNELS = 2


def run(cmd):
    proc = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    if proc.returncode != 0:
        sys.stderr.write("command failed: %s\n" % " ".join(cmd))
        sys.stderr.write(proc.stderr.decode("utf-8", "replace"))
        sys.exit(1)
    return proc


def has_audio(path):
    cmd = [
        "ffprobe", "-v", "error", "-select_streams", "a",
        "-show_entries", "stream=index", "-of", "csv=p=0", path,
    ]
    proc = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    return proc.returncode == 0 and proc.stdout.strip() != b""


def parse_size(text):
    try:
        w, h = text.lower().split("x")
        w, h = int(w), int(h)
    except ValueError:
        raise argparse.ArgumentTypeError("expected WIDTHxHEIGHT, e.g. 528x320")
    if not (16 <= w <= 2048 and 16 <= h <= 2048 and w % 2 == 0 and h % 2 == 0):
        raise argparse.ArgumentTypeError("width and height must be even, 16..2048")
    return w, h


def parse_fps(text):
    try:
        fps = Fraction(text)
    except (ValueError, ZeroDivisionError):
        raise argparse.ArgumentTypeError("invalid frame rate")
    if fps <= 0 or fps > 60:
        raise argparse.ArgumentTypeError("frame rate must be between 0 and 60")
    return fps


def main():
    ap = argparse.ArgumentParser(
        description="Convert video/audio to a DP6VID1 file for dp6play.")
    ap.add_argument("input", help="source video (anything ffmpeg can decode)")
    ap.add_argument("-o", "--output", help="output .dp6v (default: input.dp6v)")
    ap.add_argument("--fps", type=parse_fps, default=Fraction(6),
                    help="output frame rate (default: 6; 8-10 is smoother)")
    ap.add_argument("--size", type=parse_size, default=DEFAULT_SIZE,
                    help="output frame size (default: 264x160, shown at 528x320)")
    ap.add_argument("--quality", type=int, default=7,
                    help="MJPEG quality, ffmpeg -q:v 2..31 (default: 7)")
    ap.add_argument("--rate", type=int, default=DEFAULT_RATE,
                    help="PCM sample rate (default: 8000, the DP6 hardware rate)")
    ap.add_argument("--start", help="start time (ffmpeg -ss), e.g. 00:01:00")
    ap.add_argument("--duration", help="clip length (ffmpeg -t), e.g. 30")
    ap.add_argument("--no-audio", action="store_true",
                    help="ignore the input audio and write silence")
    args = ap.parse_args()

    if not 2 <= args.quality <= 31:
        ap.error("--quality must be 2..31")
    if args.rate <= 0:
        ap.error("--rate must be positive")
    for tool in ("ffmpeg", "ffprobe"):
        if not shutil.which(tool):
            ap.error("%s not found" % tool)

    src = args.input
    if not os.path.isfile(src):
        ap.error("input not found: %s" % src)
    out = args.output or os.path.splitext(src)[0] + ".dp6v"
    width, height = args.size
    fps = args.fps
    fps_text = "%d/%d" % (fps.numerator, fps.denominator)

    with tempfile.TemporaryDirectory(prefix="mkdp6v-") as td:
        frames_dir = os.path.join(td, "frames")
        os.mkdir(frames_dir)
        audio_path = os.path.join(td, "audio.pcm")

        vf = (
            "fps=%s,scale=%d:%d:force_original_aspect_ratio=decrease:flags=lanczos,"
            "pad=%d:%d:(ow-iw)/2:(oh-ih)/2:color=black,setsar=1"
            % (fps_text, width, height, width, height)
        )
        cmd = ["ffmpeg", "-hide_banner", "-loglevel", "error", "-y"]
        if args.start:
            cmd += ["-ss", args.start]
        cmd += ["-i", src]
        if args.duration:
            cmd += ["-t", args.duration]
        cmd += [
            "-map", "0:v:0", "-an", "-vf", vf, "-r", fps_text,
            "-c:v", "mjpeg", "-q:v", str(args.quality),
            "-pix_fmt", "yuvj420p", "-f", "image2",
            os.path.join(frames_dir, "%06d.jpg"),
        ]
        run(cmd)

        frame_paths = sorted(glob.glob(os.path.join(frames_dir, "*.jpg")))
        if not frame_paths:
            sys.exit("no video frames were produced")
        nframes = len(frame_paths)

        audio_ok = False
        if not args.no_audio and has_audio(src):
            cmd = ["ffmpeg", "-hide_banner", "-loglevel", "error", "-y"]
            if args.start:
                cmd += ["-ss", args.start]
            cmd += ["-i", src]
            if args.duration:
                cmd += ["-t", args.duration]
            cmd += [
                "-map", "0:a:0", "-vn", "-ac", str(DEFAULT_CHANNELS),
                "-ar", str(args.rate), "-c:a", "pcm_s16le",
                "-f", "s16le", audio_path,
            ]
            run(cmd)
            audio_ok = True
        if audio_ok:
            with open(audio_path, "rb") as f:
                pcm = f.read()
        else:
            pcm = b""

        # One frame lasts fps.den / fps.num seconds; make the PCM match the
        # exact video length so the audio clock stops with the last frame.
        samples = nframes * args.rate * fps.denominator // fps.numerator
        want_bytes = samples * DEFAULT_CHANNELS * 2
        if len(pcm) < want_bytes:
            pcm += b"\0" * (want_bytes - len(pcm))
        else:
            pcm = pcm[:want_bytes]

        sizes = [os.path.getsize(p) for p in frame_paths]
        video_offset = HEADER_SIZE
        video_data_offset = HEADER_SIZE + 4 * nframes
        audio_offset = video_data_offset + sum(sizes)

        header = struct.pack(
            "<8s8I3Q",
            MAGIC, 1, width, height,
            fps.numerator, fps.denominator,
            args.rate, DEFAULT_CHANNELS, nframes,
            video_offset, audio_offset, len(pcm),
        )
        assert len(header) == HEADER_SIZE

        with open(out, "wb") as f:
            f.write(header)
            f.write(struct.pack("<%dI" % nframes, *sizes))
            for p in frame_paths:
                with open(p, "rb") as srcf:
                    shutil.copyfileobj(srcf, f)
            f.write(pcm)

    video_bytes = sum(sizes)
    print("%s: %dx%d %s fps, %d frames, %.1f s, video %d B, audio %d B (%.1f MB)"
          % (out, width, height, fps, nframes, float(nframes / fps),
             video_bytes, len(pcm), (video_data_offset - video_offset + video_bytes
                                     + len(pcm)) / 1048576.0))


if __name__ == "__main__":
    main()
