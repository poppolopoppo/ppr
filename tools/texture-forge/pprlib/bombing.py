"""
pprlib.bombing
==============
Texture-bombing demo per the reference sheets §3:
4 micro-variants, random rotation/mirroring, macro tint noise + local hue
shift, and secondary detail clusters. Produces the naive-vs-target comparison
used by gate G9.
"""
from __future__ import annotations

from typing import Dict, List

import cv2
import numpy as np

from .core import fbm, render_material, to_u8


def _transforms(img: np.ndarray, rng: np.random.Generator) -> np.ndarray:
    k = int(rng.integers(0, 4))
    if k:
        img = np.rot90(img, k)
    if rng.random() < 0.5:
        img = img[:, ::-1]
    return np.ascontiguousarray(img)


def build_bombing(material: str = "sediment", tile: int = 256,
                  grid: int = 4, seed: int = 101) -> Dict:
    variants = [render_material(material, tile, seed + i * 37)["albedo"]
                for i in range(4)]
    rng = np.random.default_rng(seed + 5)

    naive = np.zeros((tile * grid, tile * grid, 3), np.float32)
    target = np.zeros_like(naive)

    # macro tint / local hue shift field (low-frequency, one value per tile cell)
    macro = cv2.resize(fbm(grid * 8, rng, 2, 3), (grid, grid),
                       interpolation=cv2.INTER_CUBIC)
    hue = cv2.resize(fbm(grid * 8, np.random.default_rng(seed + 9), 2, 3),
                     (grid, grid), interpolation=cv2.INTER_CUBIC)

    for gy in range(grid):
        for gx in range(grid):
            y0, x0 = gy * tile, gx * tile
            naive[y0:y0 + tile, x0:x0 + tile] = variants[0]

            v = variants[int(rng.integers(0, 4))]
            v = _transforms(v, rng)
            m = 0.90 + 0.22 * macro[gy, gx]
            lh = (hue[gy, gx] - 0.5) * 0.10
            tint = np.array([m * (1 + lh * 0.5), m, m * (1 - lh * 0.5)],
                            np.float32)
            cell = np.clip(v * tint, 0, 1)

            # secondary detail cluster: reuse a small patch from a variant
            for _ in range(2):
                ph = int(tile * 0.22)
                py = int(rng.integers(0, tile - ph))
                px = int(rng.integers(0, tile - ph))
                patch = variants[int(rng.integers(0, 4))]
                patch = _transforms(patch, rng)
                sy = int(rng.integers(0, patch.shape[0] - ph))
                sx = int(rng.integers(0, patch.shape[1] - ph))
                src = patch[sy:sy + ph, sx:sx + ph]
                yy, xx = np.mgrid[0:ph, 0:ph].astype(np.float32)
                a = np.exp(-(((xx - ph / 2) ** 2 + (yy - ph / 2) ** 2) /
                             (2 * (ph * 0.36) ** 2)))[..., None] * 0.55
                dst = cell[py:py + ph, px:px + ph]
                cell[py:py + ph, px:px + ph] = dst * (1 - a) + src * a

            target[y0:y0 + tile, x0:x0 + tile] = cell

    # rotate the grid pattern itself so the 4x4 block layout is not readable
    shift = int(rng.integers(0, grid))
    target = np.roll(target, shift * tile, axis=1)

    return {"naive": naive, "target": target, "variants": variants,
            "tile": tile, "grid": grid, "material": material}
