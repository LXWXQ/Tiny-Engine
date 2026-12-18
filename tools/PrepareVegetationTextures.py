#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""植被贴图预处理：把 ambientCG (CC0) 素材拼成引擎用的四张图。

输入（--source 目录里放 ambientCG 的 1K-JPG 压缩包，或已解压的 *_Color.jpg / *_Opacity.jpg）：
    LeafSet009  -> 阔叶叶簇图集（2x2，4 个变体）
    LeafSet019  -> 针叶枝图集（2x2）
    Bark012     -> 树皮（512，平铺）
    Foliage001  -> 草簇图集（2x2，每格一簇草叶）

输出（默认 Resources/Texture/Vegetation）：
    leaf_atlas.png     1024x1024 RGBA sRGB   2x2 叶簇（每格 512，UV 放进对应格）
    needle_atlas.png   1024x1024 RGBA sRGB   2x2 针叶枝（枝根在下方 v=0，枝梢在上方 v=1）
    bark_albedo.png     512x512  RGB  sRGB   平铺树皮
    grass_atlas.png    1024x1024 RGBA sRGB   2x2 草簇（每格 512，叶根在格底、叶尖向上）

用法：
    python tools/PrepareVegetationTextures.py --source .tmp/veg_assets
"""
import argparse
import math
import os
import zipfile

import numpy as np
from PIL import Image

LEAF_SOURCE = 'LeafSet009'
NEEDLE_SOURCE = 'LeafSet019'
BARK_SOURCE = 'Bark012'
GRASS_SOURCE = 'Foliage001'

ATLAS = 1024
CELL = 512


def find_file(source_dir, asset, suffix):
    """在 source_dir 下找 <asset>_1K-JPG<suffix>（直接解压或藏在 zip 里）。"""
    name = '%s_1K-JPG%s' % (asset, suffix)
    direct = os.path.join(source_dir, name)
    if os.path.exists(direct):
        return direct
    for root, _dirs, files in os.walk(source_dir):
        if name in files:
            return os.path.join(root, name)
    for f in sorted(os.listdir(source_dir)):
        if f.lower().endswith('.zip') and f.startswith(asset + '_'):
            with zipfile.ZipFile(os.path.join(source_dir, f)) as zf:
                for entry in zf.namelist():
                    if entry.endswith(name):
                        out_dir = os.path.join(source_dir, '_x')
                        os.makedirs(out_dir, exist_ok=True)
                        zf.extract(entry, out_dir)
                        return os.path.join(out_dir, entry)
    raise FileNotFoundError(name)


def load_cutout(source_dir, asset):
    """Color + Opacity -> RGBA，并把颜色外扩到透明区，避免 mip/双线性采样出现黑边。"""
    color = Image.open(find_file(source_dir, asset, '_Color.jpg')).convert('RGB')
    opacity = Image.open(find_file(source_dir, asset, '_Opacity.jpg')).convert('L')
    rgb = np.array(color).astype(np.float32)
    alpha = np.array(opacity).astype(np.float32)
    mask = alpha > 8.0
    filled = rgb.copy()
    # 颜色外扩：反复用已填充邻居的均值填进透明像素（仅用于 RGB，alpha 不变）。
    for _ in range(48):
        if mask.all():
            break
        acc = np.zeros_like(filled)
        cnt = np.zeros(filled.shape[:2], dtype=np.float32)
        for dy, dx in ((1, 0), (-1, 0), (0, 1), (0, -1)):
            shifted_mask = np.roll(mask, (dy, dx), (0, 1))
            shifted_rgb = np.roll(filled, (dy, dx), (0, 1))
            acc += shifted_rgb * shifted_mask[..., None]
            cnt += shifted_mask
        grow = (~mask) & (cnt > 0)
        if not grow.any():
            break
        filled[grow] = acc[grow] / cnt[grow][:, None]
        mask |= grow
    rgba = np.dstack([np.clip(filled, 0, 255), alpha]).astype(np.uint8)
    return Image.fromarray(rgba, 'RGBA')


def crop_to_alpha(img, threshold=90, pad=4):
    a = np.array(img)[..., 3] > threshold
    ys, xs = np.where(a)
    x0, x1 = max(0, xs.min() - pad), min(img.width, xs.max() + 1 + pad)
    y0, y1 = max(0, ys.min() - pad), min(img.height, ys.max() + 1 + pad)
    return img.crop((x0, y0, x1, y1))


def split_cells(img, cols, rows):
    out = []
    cw, ch = img.width // cols, img.height // rows
    for r in range(rows):
        for c in range(cols):
            out.append(crop_to_alpha(img.crop((c * cw, r * ch, (c + 1) * cw, (r + 1) * ch))))
    return out


def place_leaf(cell, leaf, base_xy, angle_deg, target_height, mirror=False):
    """把一片叶的叶柄固定到 base_xy，叶身按 angle_deg 旋转（0 = 叶尖朝上）。"""
    im = leaf
    if mirror:
        im = im.transpose(Image.FLIP_LEFT_RIGHT)
    scale = target_height / float(im.height)
    w, h = max(1, int(round(im.width * scale))), max(1, int(round(im.height * scale)))
    im = im.resize((w, h), Image.LANCZOS)
    # 叶柄在底边中点（留 2% 余量）
    anchor = (w * 0.5, h * 0.985)
    theta = math.radians(angle_deg)
    cos_t, sin_t = math.cos(theta), math.sin(theta)
    # 正向：dst = base + R(theta) * (src - anchor)   （屏幕坐标 y 向下；theta>0 视觉上为逆时针）
    # Image.transform 需要逆向映射 src = anchor + R(-theta) * (dst - base)
    bx, by = base_xy
    ax, ay = anchor
    # dst(x,y) -> src coords
    # u = x - bx, v = y - by
    # sx = ax + u*cos - v*(-sin)??  用 R(-theta): [cos sin; -sin cos]
    a = cos_t
    b = sin_t
    c = ax - (cos_t * bx + sin_t * by)
    d = -sin_t
    e = cos_t
    f = ay - (-sin_t * bx + cos_t * by)
    warped = im.transform(cell.size, Image.AFFINE, (a, b, c, d, e, f), Image.BICUBIC)
    cell.alpha_composite(warped)


def build_leaf_atlas(source_dir):
    img = load_cutout(source_dir, LEAF_SOURCE)
    leaves = split_cells(img, 3, 2)          # 6 片单叶
    print('leaf cutouts:', [l.size for l in leaves])
    atlas = Image.new('RGBA', (ATLAS, ATLAS), (0, 0, 0, 0))
    # 4 个变体：每格 512，叶柄汇到格底中部附近，叶尖向上散开。
    variants = [
        # (角度列表, 高度, 镜像标志)
        ([-46, 0, 46], 300, [False, False, True]),
        ([-62, -20, 22, 60], 286, [True, False, True, False]),
        ([-38, 8, 44], 330, [False, True, False]),
        ([-30, 30], 340, [True, False]),
    ]
    leaf_ids = [
        [0, 1, 2],
        [3, 4, 5, 1],
        [0, 4, 2],
        [5, 3],
    ]
    for i, (angles, height, mirrors) in enumerate(variants):
        cx, cy = (i % 2) * CELL, (i // 2) * CELL
        cell = Image.new('RGBA', (CELL, CELL), (0, 0, 0, 0))
        base = (CELL * 0.5, CELL * 0.90)
        for j, (ang, mir) in enumerate(zip(angles, mirrors)):
            leaf = leaves[leaf_ids[i][j]]
            place_leaf(cell, leaf, base, ang, height * (0.86 + 0.14 * ((j * 37 + i * 11) % 3) / 2.0), mir)
        atlas.paste(cell, (cx, cy))
    return atlas


def build_needle_atlas(source_dir):
    img = load_cutout(source_dir, NEEDLE_SOURCE)
    # 三根枝是横向排的：按 alpha 行带切出来。
    a = np.array(img)[..., 3] > 90
    rows = a.mean(axis=1)
    bands, start = [], None
    for y in range(img.height):
        if rows[y] > 0.02 and start is None:
            start = y
        elif rows[y] <= 0.02 and start is not None:
            if y - start > 24:
                bands.append((start, y))
            start = None
    branches = [crop_to_alpha(img.crop((0, y0, img.width, y1))) for (y0, y1) in bands]
    print('needle branches:', [b.size for b in branches])
    atlas = Image.new('RGBA', (ATLAS, ATLAS), (0, 0, 0, 0))
    cells = [branches[0], branches[1], branches[2], branches[1].transpose(Image.FLIP_LEFT_RIGHT)]
    for i, branch in enumerate(cells):
        # 原图枝根在右、枝梢在左；顺时针转 90° 后枝根在下（v=0）、枝梢在上（v=1）。
        rot = branch.transpose(Image.ROTATE_270)
        pad = 14
        scale = min((CELL - 2 * pad) / float(rot.width), (CELL - 2 * pad) / float(rot.height))
        w, h = max(1, int(rot.width * scale)), max(1, int(rot.height * scale))
        rot = rot.resize((w, h), Image.LANCZOS)
        cell = Image.new('RGBA', (CELL, CELL), (0, 0, 0, 0))
        cell.alpha_composite(rot, ((CELL - w) // 2, (CELL - h) // 2))
        atlas.paste(cell, ((i % 2) * CELL, (i // 2) * CELL))
    return atlas



def split_grass_blades(source_dir):
    """Foliage001 是一排横向排开的单根草叶（带 alpha），按列投影切出每根叶。"""
    img = load_cutout(source_dir, GRASS_SOURCE)
    a = np.array(img)[..., 3] > 90
    cols = a.mean(axis=0)
    runs, start = [], None
    for x in range(img.width):
        if cols[x] > 0.01 and start is None:
            start = x
        elif cols[x] <= 0.01 and start is not None:
            if x - start > 8:
                runs.append((start, x))
            start = None
    if start is not None and img.width - start > 8:
        runs.append((start, img.width))
    return [crop_to_alpha(img.crop((x0, 0, x1, img.height)), pad=2) for (x0, x1) in runs]


def build_grass_atlas(source_dir):
    """2x2 草簇图集：每格把 3-5 根实拍草叶按扇面摆到格底一点，像一簇从根部散开的草。"""
    blades = split_grass_blades(source_dir)
    print('grass blades:', [b.size for b in blades])
    atlas = Image.new('RGBA', (ATLAS, ATLAS), (0, 0, 0, 0))
    # (叶序号, 扇面角度, 高度占比, 根部 x 偏移(格宽比例), 镜像)
    variants = [
        # 0: 三根高草，居中
        [(0, -32, 0.88, -0.05, False), (3, 2, 0.92, 0.00, False), (6, 34, 0.84, 0.05, True)],
        # 1: 四根，偏左一簇 + 右侧斜叶
        [(1, -40, 0.80, -0.09, True), (2, -14, 0.88, -0.03, False),
         (5, 16, 0.86, 0.02, False), (7, 42, 0.78, 0.08, True)],
        # 2: 四根，宽扇面
        [(2, -46, 0.82, -0.10, False), (4, -18, 0.90, -0.04, True),
         (6, 14, 0.88, 0.02, False), (0, 44, 0.80, 0.09, True)],
        # 3: 五根，含一根枯黄叶（Foliage001 最右那根）
        [(3, -38, 0.86, -0.08, False), (5, -16, 0.80, -0.03, True),
         (1, 6, 0.90, 0.01, False), (8, 28, 0.84, 0.06, False),
         (4, 46, 0.76, 0.10, True)],
    ]
    for i, blades_def in enumerate(variants):
        cx, cy = (i % 2) * CELL, (i // 2) * CELL
        cell = Image.new('RGBA', (CELL, CELL), (0, 0, 0, 0))
        for (idx, ang, height, xoff, mir) in blades_def:
            base = (CELL * (0.5 + xoff), CELL * 0.975)
            place_leaf(cell, blades[idx % len(blades)], base, ang,
                       CELL * height, mir)
        # 裁掉旋转后越出格子的部分（place_leaf 已经按格尺寸变换，不会越界，这里保险）
        atlas.paste(cell, (cx, cy))
    return atlas


def build_bark(source_dir):
    img = Image.open(find_file(source_dir, BARK_SOURCE, '_Color.jpg')).convert('RGB')
    img = img.resize((512, 512), Image.LANCZOS)
    return img


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument('--source', default='.tmp/veg_assets')
    parser.add_argument('--out', default='Resources/Texture/Vegetation')
    args = parser.parse_args()
    os.makedirs(args.out, exist_ok=True)

    leaf = build_leaf_atlas(args.source)
    leaf.save(os.path.join(args.out, 'leaf_atlas.png'), optimize=True)
    needle = build_needle_atlas(args.source)
    needle.save(os.path.join(args.out, 'needle_atlas.png'), optimize=True)
    bark = build_bark(args.source)
    bark.save(os.path.join(args.out, 'bark_albedo.png'), optimize=True)
    grass = build_grass_atlas(args.source)
    grass.save(os.path.join(args.out, 'grass_atlas.png'), optimize=True)
    for name in ('leaf_atlas.png', 'needle_atlas.png', 'bark_albedo.png', 'grass_atlas.png'):
        p = os.path.join(args.out, name)
        print('wrote', p, os.path.getsize(p))


if __name__ == '__main__':
    main()