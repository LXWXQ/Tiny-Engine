#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""岩石贴图预处理：把 ambientCG (CC0) 素材整理成引擎用的四张图。

输入（--source 目录里放 ambientCG 的 1K-JPG 压缩包）：
    Rock058 -> A 套（灰色裂纹岩）
    Rock030 -> B 套（褐色风化岩）

输出（默认 Resources/Texture/Rock）：
    rock_a_albedo.png   1024x1024 RGB  sRGB   反照率
    rock_a_normal.png   1024x1024 RGBA 线性   RGB = NormalGL，A = 粗糙度
    rock_b_albedo.png   1024x1024 RGB  sRGB
    rock_b_normal.png   1024x1024 RGBA 线性

用法：
    python tools/PrepareRockTextures.py --source .tmp/rock_assets
"""
import argparse
import io
import os
import zipfile

import numpy as np
from PIL import Image

SETS = (('rock_a', 'Rock058'), ('rock_b', 'Rock030'))
SIZE = 1024


def read_map(source_dir, asset, suffix):
    name = '%s_1K-JPG%s.jpg' % (asset, suffix)
    for f in sorted(os.listdir(source_dir)):
        if f.lower().endswith('.zip') and f.startswith(asset + '_'):
            with zipfile.ZipFile(os.path.join(source_dir, f)) as zf:
                for entry in zf.namelist():
                    if entry.endswith(name):
                        return Image.open(io.BytesIO(zf.read(entry)))
    direct = os.path.join(source_dir, name)
    if os.path.exists(direct):
        return Image.open(direct)
    raise FileNotFoundError(name)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--source', default='.tmp/rock_assets')
    parser.add_argument('--output', default='Resources/Texture/Rock')
    args = parser.parse_args()
    os.makedirs(args.output, exist_ok=True)

    for prefix, asset in SETS:
        color = read_map(args.source, asset, '_Color').convert('RGB').resize((SIZE, SIZE), Image.LANCZOS)
        normal = read_map(args.source, asset, '_NormalGL').convert('RGB').resize((SIZE, SIZE), Image.LANCZOS)
        rough = read_map(args.source, asset, '_Roughness').convert('L').resize((SIZE, SIZE), Image.LANCZOS)

        color_arr = np.array(color, dtype=np.uint8)
        Image.fromarray(color_arr, 'RGB').save(os.path.join(args.output, prefix + '_albedo.png'))

        rgba = np.dstack([np.array(normal, dtype=np.uint8), np.array(rough, dtype=np.uint8)])
        Image.fromarray(rgba, 'RGBA').save(os.path.join(args.output, prefix + '_normal.png'))
        print('%s <- %s | albedo=%s normal+rough=%s' % (prefix, asset, color_arr.shape, rgba.shape))


if __name__ == '__main__':
    main()
