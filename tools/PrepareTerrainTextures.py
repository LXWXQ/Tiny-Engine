#!/usr/bin/env python3
"""Pack the eight terrain layer texture sets from ambientCG 1K-JPG scans.

The terrain material (set 2, see docs/30-systems/terrain-materials.md) wants 32
PNG files in Resources/Texture/Terrain/:

    albedo_<layer>.png   1024  sRGB     <- <Asset>_1K-JPG_Color.jpg
    normal_<layer>.png   1024  linear   <- <Asset>_1K-JPG_NormalDX.jpg
    height_<layer>.png    512  linear   <- <Asset>_1K-JPG_Displacement.jpg
    roughness_<layer>.png 512  linear   <- <Asset>_1K-JPG_Roughness.jpg

with <layer> in sand / grass / rock / snow / dirt / forest / gravel / drygrass.

Download the source archives (CC0, https://ambientcg.com) and unpack them so
that each asset sits in its own folder:

    https://ambientcg.com/get?file=Ground054_1K-JPG.zip   -> sand
    https://ambientcg.com/get?file=Grass004_1K-JPG.zip    -> grass
    https://ambientcg.com/get?file=Rock058_1K-JPG.zip     -> rock
    https://ambientcg.com/get?file=Snow010A_1K-JPG.zip    -> snow
    https://ambientcg.com/get?file=Ground048_1K-JPG.zip   -> dirt
    https://ambientcg.com/get?file=Ground020_1K-JPG.zip   -> forest
    https://ambientcg.com/get?file=Gravel041_1K-JPG.zip   -> gravel

drygrass has no dedicated CC0 scan in the library, so it is synthesised from
Grass004 (same normal / displacement / roughness tiles, albedo recoloured to
straw yellow while keeping the blade luminance detail).

Two conversions are lossy on purpose:

* Height maps feed the layer height blend, so every layer is normalised to the
  same mean (0.5) and contrast (std 0.22). The raw scans have absolute offsets
  (sand averages 0.65, grass 0.34), so without this sand would out-vote grass at
  every border just because of its sensor range.
* Roughness is remapped to a physically plausible matte target per layer while
  keeping the scan's local variation: grass scans average 0.26 (a wet-lawn
  gloss) which reads as plastic on a 30 m hillside.

The normal maps use ambientCG's NormalDX variant: the shader samples a normal
map's green as +V (stb_image rows run top to bottom, so +V points "down" the
image) and reconstructs tangent-space Y as -d(height)/dV. NormalGL would light
the terrain from the wrong side of every bump.

Usage:
    python tools/PrepareTerrainTextures.py --source .tmp/acg
    python tools/PrepareTerrainTextures.py --source .tmp/acg --dry-run
"""
from __future__ import annotations

import argparse
from pathlib import Path

import numpy as np
from PIL import Image

# layer -> ambientCG asset id
ASSETS = {
    "sand": "Ground054",
    "grass": "Grass004",
    "rock": "Rock058",
    "snow": "Snow010A",
    "dirt": "Ground048",
    "forest": "Ground020",
    "gravel": "Gravel041",
}
# layer -> asset id whose tiles are reused with a recoloured albedo
SYNTHETIC = {"drygrass": "Grass004"}
LAYERS = ["sand", "grass", "rock", "snow", "dirt", "forest", "gravel", "drygrass"]
SIZES = {"albedo": 1024, "normal": 1024, "height": 512, "roughness": 512}
SUFFIX = {"albedo": "Color", "normal": "NormalDX", "height": "Displacement", "roughness": "Roughness"}
# roughness target (mean, std); see module docstring
ROUGH_TARGET = {
    "sand": (0.86, 0.04),
    "grass": (0.80, 0.06),
    "rock": (0.72, 0.10),
    "snow": (0.55, 0.06),
    "dirt": (0.86, 0.05),
    "forest": (0.82, 0.07),
    "gravel": (0.78, 0.08),
    "drygrass": (0.88, 0.05),
}
HEIGHT_MEAN = 0.5
HEIGHT_STD = 0.22
DRY_GRASS_TARGET_LUMA = 0.42


def _save(im: Image.Image, path: Path, dry: bool) -> None:
    if dry:
        print(f"would write {path} {im.size[0]}x{im.size[1]} {im.mode}")
        return
    path.parent.mkdir(parents=True, exist_ok=True)
    im.save(path, optimize=True, compress_level=9)
    arr = np.asarray(im, dtype=np.float32) / 255.0
    print(f"{str(path):46s} {im.size[0]}x{im.size[1]} {im.mode:4s} "
          f"{path.stat().st_size / 1024:8.1f} KB mean={arr.mean():.3f} std={arr.std():.3f}")


def _height(im: Image.Image) -> Image.Image:
    arr = np.asarray(im, dtype=np.float32) / 255.0
    out = np.clip(HEIGHT_MEAN + (arr - float(arr.mean())) * (HEIGHT_STD / max(float(arr.std()), 1e-4)), 0.0, 1.0)
    return Image.fromarray(np.round(out * 255.0).astype(np.uint8), "L")


def _roughness(im: Image.Image, layer: str) -> Image.Image:
    arr = np.asarray(im, dtype=np.float32) / 255.0
    target_mean, target_std = ROUGH_TARGET[layer]
    out = np.clip(target_mean + (arr - float(arr.mean())) *
                  (target_std / max(float(arr.std()), 1e-4)), 0.05, 0.98)
    return Image.fromarray(np.round(out * 255.0).astype(np.uint8), "L")


def _drygrass(im: Image.Image) -> Image.Image:
    """Recolour a green grass scan to sun-dried straw while keeping blade detail."""
    arr = np.asarray(im.convert("RGB"), dtype=np.float32) / 255.0
    lum = (arr * np.array([0.299, 0.587, 0.114], dtype=np.float32)).sum(axis=2, keepdims=True)
    warm = np.clip(arr * np.array([1.62, 1.02, 0.52], dtype=np.float32), 0.0, 1.0)
    out = 0.30 * lum + 0.70 * warm
    # Keep the same average brightness as the source scan, so the layer does
    # not read brighter than the green grass right next to it.
    out_luma = float((out * np.array([0.299, 0.587, 0.114], dtype=np.float32)).sum(axis=2).mean())
    src_luma = float(lum.mean())
    out = np.clip(out * (src_luma / max(out_luma, 1e-4)), 0.0, 1.0)
    return Image.fromarray(np.round(out * 255.0).astype(np.uint8), "RGB")


def pack(source: Path, out: Path, dry: bool) -> int:
    missing = 0
    for layer in LAYERS:
        asset = ASSETS.get(layer) or SYNTHETIC[layer]
        for mapname, suffix in SUFFIX.items():
            src = source / asset / f"{asset}_1K-JPG_{suffix}.jpg"
            if not src.exists():
                print(f"missing source scan: {src}")
                missing += 1
                continue
            size = SIZES[mapname]
            im = Image.open(src)
            im = im.convert("L" if mapname in ("height", "roughness") else "RGB")
            im = im.resize((size, size), Image.LANCZOS)
            if mapname == "height":
                im = _height(im)
            elif mapname == "roughness":
                im = _roughness(im, layer)
            elif mapname == "albedo" and layer in SYNTHETIC:
                im = _drygrass(im)
            _save(im, out / f"{mapname}_{layer}.png", dry)
    if not dry:
        total = sum(f.stat().st_size for f in out.glob("*.png"))
        print(f"total {total / 1024 / 1024:.2f} MB in {out}")
    return missing


def main() -> int:
    ap = argparse.ArgumentParser(description="Pack terrain layer texture sets from ambientCG scans")
    ap.add_argument("--source", type=Path, default=Path(".tmp/acg"), help="folder holding <Asset>/<Asset>_1K-JPG_*.jpg")
    ap.add_argument("--out", type=Path, default=Path("Resources/Texture/Terrain"))
    ap.add_argument("--dry-run", action="store_true", help="resolve and resize only, do not write PNGs")
    args = ap.parse_args()
    return 1 if pack(args.source, args.out, args.dry_run) else 0


if __name__ == "__main__":
    raise SystemExit(main())
