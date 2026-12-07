#!/usr/bin/env python3
"""Generate a deterministic large OBJ heightfield + scene JSON for bench.

The P6 acceptance criteria (-40% geometry pass, -60% cluster culling) need a
scene with about 2,000,000 triangles; the built-in scenes top out at ~337k.
This script writes a shared-vertex quad grid, so the file stays near 50 MB
instead of ~90 MB for a soup of triangles.

    python tools/GenerateLargeScene.py                # 1000x1000 quads = 2,000,000 tris
    python tools/GenerateLargeScene.py --tris 500000  # 500x500 quads   =   500,000 tris

Outputs (both under build/, which is git-ignored):
    build/assets/<name>.obj
    build/assets/<name>.scene.json   (one entity, absolute mesh path)

The scene JSON is generated next to the OBJ on purpose: the OBJ is a local
artifact and must not be committed, while the bench scenario only needs the
scene path. Regenerate after changing --tris/--size.
"""

import argparse
import json
import math
import os

REPO_ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def height(x, z):
    # Three sine octaves, max amplitude ~3.4 world units. Gentle enough that the
    # fixed bench camera (y=5.21) stays above the surface near the origin.
    return (2.2 * math.sin(0.021 * x) * math.cos(0.019 * z)
            + 0.9 * math.sin(0.083 * x + 0.6) * math.sin(0.071 * z - 0.4)
            + 0.35 * math.sin(0.31 * x) * math.cos(0.27 * z))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--tris", type=int, default=2000000, help="target triangle count (2*N*N)")
    ap.add_argument("--size", type=float, default=400.0, help="grid extent in world units")
    ap.add_argument("--name", default="p6-2m")
    ap.add_argument("--out-dir", default=os.path.join(REPO_ROOT, "build", "assets"))
    args = ap.parse_args()

    n = int(round(math.sqrt(args.tris / 2.0)))
    tris = 2 * n * n
    step = args.size / n
    half = args.size * 0.5
    os.makedirs(args.out_dir, exist_ok=True)
    obj_path = os.path.join(args.out_dir, args.name + ".obj")
    scene_path = os.path.join(args.out_dir, args.name + ".scene.json")

    tiles = 8.0
    xs = [-half + i * step for i in range(n + 1)]
    with open(obj_path, "w", encoding="ascii", newline="\n") as f:
        f.write("# %s: %dx%d quads = %d tris, %.1f x %.1f world units\n" % (args.name, n, n, tris, args.size, args.size))
        for i in range(n + 1):
            x = xs[i]
            for j in range(n + 1):
                z = xs[j]
                f.write("v %.3f %.3f %.3f\n" % (x, height(x, z), z))
        # A2（决策 168）：每顶点一条 vt —— 没有 UV 时贴图采样会退化成单个纹素，
        # 法线贴图/粗糙度贴图等于没贴。UV 按 8 次平铺，2 米的网格上能看出细节。
        for i in range(n + 1):
            u = tiles * i / float(n)
            for j in range(n + 1):
                v = tiles * j / float(n)
                f.write("vt %.4f %.4f\n" % (u, v))
        for i in range(n):
            row = i * (n + 1) + 1
            nxt = row + (n + 1)
            for j in range(n):
                a = row + j
                b = row + j + 1
                c = nxt + j + 1
                d = nxt + j
                f.write("f %d/%d %d/%d %d/%d %d/%d\n" % (a, a, b, b, c, c, d, d))

    entity = {
        "name": "P6Large",
        "parent": -1,
        "mesh": os.path.abspath(obj_path).replace("\\", "\\\\"),
        "translation": [0.0, 0.0, 0.0],
        "rotation": [0.0, 0.0, 0.0],
        "scale": [1.0, 1.0, 1.0],
        # 只加法线贴图（配合上面的 vt）：平坦灰面会让 p6 金标看不出 meshlet
        # 接缝，贴了法线才有可比较的高频细节。粗糙度贴图不加 —— 灰度图会
        # 把 roughness 从 0.92 拉到 0.5 一带，画面变成高光过曝，判据反而变糊。
        "material": {
            "name": "__EngineDefault",
            "baseColorFactor": [0.62, 0.64, 0.68, 1.0],
            "metallicFactor": 0.0,
            "roughnessFactor": 0.92,
            "normalMap": "Texture/normal.jpg",
            # normal.jpg 本身几乎是平的（三通道均值 128/128/255、std≈1.2），
            # 光靠它看不出接缝；albedo.jpg 有真实高频纹理（std≈11~23），
            # 8x 平铺后能直接暴露 meshlet 接缝与 LOD 跳变。
            "albedoMap": "Texture/albedo.jpg",
        },
    }
    with open(scene_path, "w", encoding="ascii", newline="\n") as f:
        json.dump({"entities": [entity]}, f, indent=2)
        f.write("\n")

    print("[gen] %s: %d quads, %d tris, %d verts" % (obj_path, n * n, tris, (n + 1) * (n + 1)))
    print("[gen] obj %.1f MB, scene %s" % (os.path.getsize(obj_path) / (1024.0 * 1024.0), scene_path))


if __name__ == "__main__":
    main()
