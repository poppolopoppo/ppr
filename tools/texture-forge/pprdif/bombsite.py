"""pprdif.bombsite
=================
Texture-bombing composites for diffusion variants.

The compositing loop is the pprlib.bombing math (rotation/mirror, macro tint
+ local hue shift, secondary detail clusters, grid roll) run over supplied
variant albedos instead of fresh render_material calls — pprlib files stay
unedited, and the RNG streams are seeded the same way so behaviour matches
the procedural pipeline's G9 demo.
"""
from __future__ import annotations

from typing import List

import cv2
import numpy as np

from pprlib.core import fbm


def _transforms(img: np.ndarray, rng: np.random.Generator) -> np.ndarray:
    k = int(rng.integers(0, 4))
    if k:
        img = np.rot90(img, k)
    if rng.random() < 0.5:
        img = img[:, ::-1]
    return np.ascontiguousarray(img)


def bombed_cell(variants: List[np.ndarray], rng: np.random.Generator
                ) -> np.ndarray:
    """One bombed grid cell: pick, transform, then secondary detail
    clusters (macro tint is applied once at grid level in bombed_grid)."""
    tile = variants[0].shape[0]
    v = _transforms(np.clip(variants[int(rng.integers(0, len(variants)))], 0, 1),
                    rng)
    cell = v
    for _ in range(2):
        ph = int(tile * 0.22)
        py = int(rng.integers(0, tile - ph))
        px = int(rng.integers(0, tile - ph))
        patch = variants[int(rng.integers(0, len(variants)))]
        patch = _transforms(patch, rng)
        sy = int(rng.integers(0, patch.shape[0] - ph))
        sx = int(rng.integers(0, patch.shape[1] - ph))
        src = patch[sy:sy + ph, sx:sx + ph]
        yy, xx = np.mgrid[0:ph, 0:ph].astype(np.float32)
        a = np.exp(-(((xx - ph / 2) ** 2 + (yy - ph / 2) ** 2) /
                     (2 * (ph * 0.36) ** 2)))[..., None] * 0.55
        dst = cell[py:py + ph, px:px + ph]
        cell[py:py + ph, px:px + ph] = dst * (1 - a) + src * a
    return cell


def bombed_grid(variants: List[np.ndarray], tile: int, grid: int, seed: int
                ) -> np.ndarray:
    """Whole 4x4 bombed target from the variant set (seam removal roll kept)."""
    rng = np.random.default_rng(seed + 5)
    target = np.zeros((tile * grid, tile * grid, 3), np.float32)
    # macro tint / hue value per cell, drawn in the same order as pprlib.bombing
    macro = cv2.resize(fbm(grid * 8, rng, 2, 3), (grid, grid),
                       interpolation=cv2.INTER_CUBIC)
    hue = cv2.resize(fbm(grid * 8, np.random.default_rng(seed + 9), 2, 3),
                     (grid, grid), interpolation=cv2.INTER_CUBIC)
    vs = [np.clip(v, 0, 1) for v in variants]
    for gy in range(grid):
        for gx in range(grid):
            cell = bombed_cell(vs, rng)
            m = 0.90 + 0.22 * macro[gy, gx]
            lh = (hue[gy, gx] - 0.5) * 0.10
            tint = np.array([m * (1 + lh * 0.5), m, m * (1 - lh * 0.5)],
                            np.float32)
            target[gy * tile:(gy + 1) * tile, gx * tile:(gx + 1) * tile] = \
                np.clip(cell * tint, 0, 1)
    shift = int(rng.integers(0, grid))
    return np.roll(target, shift * tile, axis=1)
