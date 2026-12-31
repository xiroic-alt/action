#!/usr/bin/env python3
"""从一张已拼接好的扫描图生成自动回放帧序列（PGM P5, 640x480）。

用法：python3 make_replay_frames.py <good_scan.png> <out_dir> [--step 18]
帧数需满足引擎窗口规则：32 + 24*k（32/56/80...），否则末尾窗口会报 window_range_mismatch。
"""
import argparse, os
from PIL import Image

def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("source")
    ap.add_argument("out_dir")
    ap.add_argument("--step", type=int, default=18)
    ap.add_argument("--frame", type=int, default=640)
    ap.add_argument("--height", type=int, default=480)
    a = ap.parse_args()
    im = Image.open(a.source).convert("L")
    os.makedirs(a.out_dir, exist_ok=True)
    w, h = im.size
    n = 0
    x = 0
    while x + a.frame <= w:
        im.crop((x, 0, x + a.frame, min(h, a.height))).save(
            os.path.join(a.out_dir, f"frame_{n:04d}.pgm"))
        n += 1
        x += a.step
    print(f"frames={n} (need 32+24*k for the scanner window rule)")

if __name__ == "__main__":
    main()
