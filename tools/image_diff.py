#!/usr/bin/env python3
"""Full-resolution golden-image diff (P8-4, decision 131).

Why this exists: the old golden compare inside tools/Screenshot.ps1 sampled every
other pixel with System.Drawing.GetPixel and reported a single number, so a defect
that covers 0.09% of the frame (the LOD pinholes of decision 126) could pass. This
script compares every pixel and separates two failure modes that need different
fixes:

  * shading差  -- the coarse LOD genuinely looks different (expected for LOD)
  * hole_like  -- pixels that are almost black now but were not before (真缺陷)

Definitions are fixed here so every decision quotes the same numbers:
  mean        average over all pixels of (|dR|+|dG|+|dB|)/3
  mean_diff   average over *differing* pixels of max(|dR|,|dG|,|dB|)  (决策 121/125 的口径)
  diff_px     pixels with any channel difference
  over8       pixels with max(|dR|,|dG|,|dB|) > --threshold
  hole_like   over8 pixels whose current max channel < --hole-level
  bbox        tight box around diff_px (x0,y0)-(x1,y1), inclusive

Usage:
  python tools/image_diff.py --baseline a.png --current b.png [--diff out.png]
                             [--threshold 8] [--hole-level 40]
                             [--max-mean 2.0] [--max-over8-percent 1.0] [--json]

Exit code: 0 ok, 1 threshold exceeded, 2 usage/IO error. ASCII-only on purpose.
"""

import argparse
import json
import os
import sys


def fail(message, code=2):
    sys.stderr.write("[diff] %s\n" % message)
    return code


def main(argv):
    parser = argparse.ArgumentParser(add_help=True)
    parser.add_argument("--baseline", required=True)
    parser.add_argument("--current", required=True)
    parser.add_argument("--diff", default="")
    parser.add_argument("--threshold", type=int, default=8)
    parser.add_argument("--hole-level", type=int, default=40)
    parser.add_argument("--max-mean", type=float, default=-1.0)
    parser.add_argument("--max-over8-percent", type=float, default=-1.0)
    parser.add_argument("--label", default="")
    parser.add_argument("--json", action="store_true")
    args = parser.parse_args(argv)

    for path in (args.baseline, args.current):
        if not os.path.isfile(path):
            return fail("missing image: %s" % path)

    try:
        import numpy as np
        from PIL import Image, ImageChops  # noqa: F401  (ImageChops kept for API parity)
    except ImportError as exc:
        return fail("needs Pillow + numpy (%s); pip install pillow numpy" % exc)

    a_img = Image.open(args.baseline).convert("RGB")
    b_img = Image.open(args.current).convert("RGB")
    if a_img.size != b_img.size:
        return fail("size mismatch: baseline %dx%d vs current %dx%d" % (
            a_img.size[0], a_img.size[1], b_img.size[0], b_img.size[1]))

    a = np.asarray(a_img, dtype=np.int16)
    b = np.asarray(b_img, dtype=np.int16)
    d = np.abs(a - b)
    d_max = d.max(axis=2)
    total = int(d_max.size)

    mean = float(d.mean())
    diff_px = int((d_max > 0).sum())
    mean_diff = float(d_max[d_max > 0].mean()) if diff_px else 0.0
    max_diff = int(d_max.max())
    over = int((d_max > args.threshold).sum())
    hole = int(((d_max > args.threshold) & (b.max(axis=2) < args.hole_level)).sum())

    bbox = None
    ys, xs = np.nonzero(d_max > 0)
    if xs.size:
        bbox = [int(xs.min()), int(ys.min()), int(xs.max()), int(ys.max())]

    def pct(count):
        return 100.0 * count / float(total) if total else 0.0

    if args.diff:
        amp = np.clip(d.astype(np.int32) * 8, 0, 255).astype(np.uint8)
        hole_mask = (d_max > args.threshold) & (b.max(axis=2) < args.hole_level)
        amp[hole_mask] = (255, 0, 0)
        out_dir = os.path.dirname(os.path.abspath(args.diff))
        if out_dir and not os.path.isdir(out_dir):
            os.makedirs(out_dir)
        Image.fromarray(amp, "RGB").save(args.diff)

    record = {
        "label": args.label,
        "baseline": args.baseline,
        "current": args.current,
        "width": a_img.size[0],
        "height": a_img.size[1],
        "mean": round(mean, 4),
        "mean_diff": round(mean_diff, 4),
        "max_diff": max_diff,
        "diff_px": diff_px,
        "diff_percent": round(pct(diff_px), 4),
        "over8": over,
        "over8_percent": round(pct(over), 4),
        "hole_like": hole,
        "hole_percent": round(pct(hole), 4),
        "bbox": bbox,
        "threshold": args.threshold,
        "hole_level": args.hole_level,
    }

    if args.json:
        print(json.dumps(record, ensure_ascii=True))
    else:
        print("[diff] %dx%d mean=%.4f mean_diff=%.2f max=%d diff_px=%d (%.3f%%) over%d=%d (%.3f%%) hole_like=%d (%.3f%%) bbox=%s" % (
            record["width"], record["height"], record["mean"], mean_diff, max_diff, diff_px, pct(diff_px),
            args.threshold, over, pct(over), hole, pct(hole),
            "-" if bbox is None else "(%d,%d)-(%d,%d)" % tuple(bbox)))

    failed = False
    if args.max_mean >= 0.0 and mean > args.max_mean:
        sys.stderr.write("[diff] FAIL mean %.4f > %.4f\n" % (mean, args.max_mean))
        failed = True
    if args.max_over8_percent >= 0.0 and pct(over) > args.max_over8_percent:
        sys.stderr.write("[diff] FAIL over%d %.3f%% > %.3f%%\n" % (
            args.threshold, pct(over), args.max_over8_percent))
        failed = True
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
