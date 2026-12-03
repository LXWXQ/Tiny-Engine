#!/usr/bin/env python3
"""Capture a frame sequence for temporal-variance measurement (P5 criterion 2).

Why this exists: measuring temporal variance needs N *consecutive* frames from the
same camera with the same settings, and the engine only screenshots one frame per
run (--screenshot-frame). Separate runs are equivalent because the engine is
deterministic (verified: with TAA off, ten runs give byte-identical frames), so
this driver runs one process per frame and only changes the capture index.

Two gotchas it encodes, both found the hard way (decision 141):
  * the authoritative render settings live in config/engine.json, NOT in the
    scene's sceneComponents -- so each arm rewrites engine.json before running;
  * engine.json is rewritten by the engine on exit, so the original is restored
    in a finally block and the arms are written fresh for every capture.

Usage:
  python tools/capture_temporal.py --out build-ninja/passtime/arm141 \
      --scene tools/scenes/probe/m141-temporal-accum.scene.json \
      --camera "0,1,4.2,0,210" --frames 40-49

Arms (each is a set of engine.json overrides):
  nohistory  taa on,  blend 0.0   -- fresh jittered render every frame (baseline)
  accum      taa on,  blend 0.9   -- temporal accumulation (the thing under test)
  taaoff     taa off              -- control: must be byte-identical across frames

Exit code: 0 ok, 2 usage/IO error. ASCII-only on purpose.
"""

import argparse
import io
import json
import os
import shutil
import subprocess
import sys

ARMS = {
    "nohistory": {"enabled": True, "blend": 0.0},
    "accum": {"enabled": True, "blend": 0.9},
    "taaoff": {"enabled": False, "blend": 0.9},
}

STATIC_OFF = ["clouds", "water", "vegetation", "fog", "motionBlur"]


def fail(message, code=2):
    sys.stderr.write("[grab] %s\n" % message)
    return code


def parse_frames(spec):
    if "-" in spec:
        first, last = spec.split("-", 1)
        return list(range(int(first), int(last) + 1))
    return [int(part) for part in spec.split(",") if part.strip()]


def write_config(path, arm):
    with io.open(path, encoding="utf-8-sig") as handle:
        data = json.load(handle)
    settings = data["engineSettings"]
    settings["taa"]["enabled"] = arm["enabled"]
    settings["taa"]["blend"] = arm["blend"]
    settings["taa"]["jitterScale"] = 1.0
    for key in STATIC_OFF:
        if key in settings:
            settings[key]["enabled"] = False
    with io.open(path, "w", encoding="utf-8", newline="\n") as handle:
        handle.write(json.dumps(data, ensure_ascii=False, indent=2) + "\n")


def main(argv):
    parser = argparse.ArgumentParser(description="capture frames for temporal-variance measurement")
    parser.add_argument("--out", required=True, help="output directory (one subdirectory per arm)")
    parser.add_argument("--scene", required=True, help="scene file passed to --scene")
    parser.add_argument("--camera", required=True, help="--camera value, e.g. \"0,1,4.2,0,210\"")
    parser.add_argument("--frames", default="40-49", help="frame numbers, either 40-49 or 40,42,44")
    parser.add_argument("--arms", default="nohistory,accum,taaoff", help="comma separated arm names")
    parser.add_argument("--exe", default=os.path.join("build-ninja", "Release", "TinyEngine.exe"))
    parser.add_argument("--config", default=os.path.join("config", "engine.json"))
    parser.add_argument("--extra", nargs=argparse.REMAINDER, default=[],
                        help="extra engine arguments, appended verbatim")
    args = parser.parse_args(argv[1:])

    if not os.path.exists(args.exe):
        raise SystemExit(fail("engine not found: %s (build it first)" % args.exe))
    frames = parse_frames(args.frames)
    if not frames:
        raise SystemExit(fail("no frames parsed from %r" % args.frames))
    arms = [name.strip() for name in args.arms.split(",") if name.strip()]
    unknown = [name for name in arms if name not in ARMS]
    if unknown:
        raise SystemExit(fail("unknown arm(s): %s (known: %s)" % (", ".join(unknown), ", ".join(sorted(ARMS)))))

    backup = args.config + ".temporal-backup"
    shutil.copyfile(args.config, backup)
    try:
        for name in arms:
            directory = os.path.join(args.out, name)
            os.makedirs(directory, exist_ok=True)
            for frame in frames:
                write_config(args.config, ARMS[name])
                target = os.path.join(directory, "f%d.png" % frame)
                command = [args.exe, "--scene", args.scene, "--selftest", str(frames[-1] + 2),
                           "--screenshot-frame", str(frame), "--screenshot", target,
                           "--camera", args.camera, "--set", "r.ui.panels=0", "--hidden"] + list(args.extra)
                proc = subprocess.run(command, capture_output=True, text=True,
                                      encoding="utf-8", errors="replace")
                if not os.path.exists(target):
                    sys.stderr.write("[grab] frame %d of %s produced no screenshot\n" % (frame, name))
                    if proc.stdout:
                        sys.stderr.write(proc.stdout[-2000:] + "\n")
                    return fail("capture failed", 1)
            print("[grab] %s | %d frames -> %s" % (name, len(frames), directory))
    finally:
        if os.path.exists(backup):
            shutil.move(backup, args.config)
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))