#!/usr/bin/env python3
"""Temporal variance of a fixed camera over a frame sequence (P5 criterion 2).

Why this exists: the P5 acceptance item is "static-region temporal variance drops
by >= 30%", but every visual instrument in the repo compared two frames only
(image_diff.py, Validate.ps1). This script reduces a captured frame sequence to
one number per arm so the arm comparison is reproducible.

  mean_std      per-pixel std over the frame stack, averaged over all pixels
  lit_mean_std  the same average restricted to the lit mask (see below)
  p99_std       that std map's 99th percentile (isolates the worst 1% of pixels)
  frac_over1    share of pixels whose std exceeds 1.0 (visible shimmer)
  mean_frame    mean of the per-frame mean, so exposure drift is visible

The lit mask keeps pixels that are not pure black in the temporal mean. A frame
that is 85% empty background would otherwise dilute the number: the decision has
to be quoted on the region where geometry actually is.

The reduction is measured between two runs of this script (same camera, same
geometry, different temporal setting):

  python tools/temporal_variance.py --dir frames/accum [--out accum.json]
  python tools/temporal_variance.py --baseline base.json --current cur.json \
         [--target-reduction 0.30] [--metric lit_mean_std]

Exit code: 0 ok, 1 target not met, 2 usage/IO error. ASCII-only on purpose.
"""

import argparse
import glob
import json
import os
import sys


def fail(message, code=2):
    sys.stderr.write("[var] %s\n" % message)
    return code


def measure(directory, mask_min_luma):
    try:
        import numpy as np
        from PIL import Image
    except ImportError as exc:
        raise SystemExit(fail("numpy/Pillow missing: %s" % exc))
    paths = sorted(glob.glob(os.path.join(directory, "*.png")))
    if len(paths) < 2:
        raise SystemExit(fail("need at least 2 frames in %s (found %d)" % (directory, len(paths))))
    first = np.asarray(Image.open(paths[0]).convert("RGB"), dtype=np.float32)
    height, width = first.shape[0], first.shape[1]
    stack = np.empty((len(paths), height, width, 3), dtype=np.float32)
    stack[0] = first
    for index, path in enumerate(paths[1:], start=1):
        stack[index] = np.asarray(Image.open(path).convert("RGB"), dtype=np.float32)
    std_luma = stack.std(axis=0).mean(axis=2)             # [H, W]
    mean_luma = stack.mean(axis=(0, 3))                   # [H, W]
    lit = mean_luma > mask_min_luma
    lit_count = int(lit.sum())
    frame_mean = stack.mean(axis=(1, 2, 3))
    return {
        "dir": directory,
        "frames": len(paths),
        "width": int(width),
        "height": int(height),
        "mask_min_luma": mask_min_luma,
        "lit_frac": float(lit.mean()),
        "mean_std": float(std_luma.mean()),
        "lit_mean_std": float(std_luma[lit].mean()) if lit_count else 0.0,
        "p99_std": float(np.percentile(std_luma, 99.0)),
        "lit_p99_std": float(np.percentile(std_luma[lit], 99.0)) if lit_count else 0.0,
        "max_std": float(std_luma.max()),
        "frac_over1": float((std_luma > 1.0).mean()),
        "lit_frac_over1": float((std_luma[lit] > 1.0).mean()) if lit_count else 0.0,
        "mean_frame": float(frame_mean.mean()),
        "frame_mean_spread": float(frame_mean.max() - frame_mean.min()),
    }


def print_report(result):
    print("[var] dir=%s frames=%d %dx%d lit=%.2f%%"
          % (result["dir"], result["frames"], result["width"], result["height"], result["lit_frac"] * 100.0))
    print("[var] mean_std=%.4f lit_mean_std=%.4f p99_std=%.4f lit_p99_std=%.4f max_std=%.4f"
          % (result["mean_std"], result["lit_mean_std"], result["p99_std"],
             result["lit_p99_std"], result["max_std"]))
    print("[var] frac_over1=%.4f%% lit_frac_over1=%.4f%% mean_frame=%.3f spread=%.4f"
          % (result["frac_over1"] * 100.0, result["lit_frac_over1"] * 100.0,
             result["mean_frame"], result["frame_mean_spread"]))


def main(argv):
    parser = argparse.ArgumentParser(description="temporal variance of a frame sequence")
    parser.add_argument("--dir", help="directory holding the frame sequence (*.png)")
    parser.add_argument("--out", help="write the measurement JSON here")
    parser.add_argument("--baseline", help="baseline measurement JSON")
    parser.add_argument("--current", help="current measurement JSON")
    parser.add_argument("--target-reduction", type=float, default=0.30)
    parser.add_argument("--metric", default="lit_mean_std",
                        choices=["mean_std", "lit_mean_std"])
    parser.add_argument("--mask-min-luma", type=float, default=1.0)
    parser.add_argument("--json", action="store_true")
    args = parser.parse_args(argv[1:])

    if args.dir:
        result = measure(args.dir, args.mask_min_luma)
        if args.out:
            with open(args.out, "w", encoding="utf-8", newline="\n") as handle:
                handle.write(json.dumps(result, indent=2, sort_keys=True) + "\n")
        if not args.json:
            print_report(result)
        else:
            sys.stdout.write(json.dumps(result, sort_keys=True) + "\n")

    if args.baseline and args.current:
        try:
            with open(args.baseline, encoding="utf-8") as handle:
                base = json.load(handle)
            with open(args.current, encoding="utf-8") as handle:
                cur = json.load(handle)
        except OSError as exc:
            raise SystemExit(fail("cannot read measurement: %s" % exc))
        if base[args.metric] <= 0.0:
            raise SystemExit(fail("baseline %s is zero -- the sequence is deterministic, "
                                  "pick the jittered arm" % args.metric))
        reduction = 1.0 - cur[args.metric] / base[args.metric]
        print("[var] metric=%s baseline=%.4f (%s)" % (args.metric, base[args.metric], base["dir"]))
        print("[var] metric=%s current =%.4f (%s)" % (args.metric, cur[args.metric], cur["dir"]))
        print("[var] reduction=%.2f%% (target %.2f%%)" % (reduction * 100.0, args.target_reduction * 100.0))
        if args.json:
            sys.stdout.write(json.dumps({"reduction": reduction, "target": args.target_reduction,
                                         "metric": args.metric, "baseline": base,
                                         "current": cur}, sort_keys=True) + "\n")
        if reduction < args.target_reduction:
            print("[var] FAIL: temporal variance reduction below target")
            return 1
        print("[var] PASS: temporal variance reduction met")
        return 0
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))