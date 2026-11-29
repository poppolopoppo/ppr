"""pprdif.tiles
==============
Transition-tile cutting for diffusion albedos.

The mask / corner-bit / complement contract is pprlib.autotile's and is used
UNTOUCHED: case_mask + custom_mask supply the 16 marching-squares masks plus
bridge/blob, complements stay exact `1 - mask`, and the demo map + atlas
preview reuse build_demo_map / display_atlas with the same signatures.

Only difference from the procedural atlas: the texture under the mask is a
given full-bleed periodic albedo (diffusion output or procedural fallback
from stage A), not a fresh render_material call.
"""
from __future__ import annotations

from typing import Dict

import cv2
import numpy as np

from pprlib.autotile import (CASE_NAMES, build_demo_map, case_mask,
                             custom_mask, display_atlas)
from pprlib.core import encode_normal, smoothstep, to_u8


def cut_tile(albedo: np.ndarray, mask: np.ndarray, size: int) -> Dict:
    """Apply the autotile pile-lip treatment to a supplied periodic albedo.

    Same bevel / warm-rim / silhouette-line math as pprlib.autotile
    _tile_from_material, minus the internal render_material call.
    """
    a = np.clip(albedo, 0, 1)[:size, :size].copy()
    h = (a.mean(axis=2) * 4.0).astype(np.float32)

    mb = (mask > 0.5).astype(np.uint8)
    dist = cv2.distanceTransform(mb, cv2.DIST_L2, 5)
    lip = smoothstep(0.0, size * 0.075, dist)
    h2 = h * (0.25 + 0.75 * lip) + lip * 3.0

    gx = (np.roll(h2, -1, 1) - np.roll(h2, 1, 1)) * 0.5
    gy = (np.roll(h2, -1, 0) - np.roll(h2, 1, 0)) * 0.5
    nz = np.ones_like(gx) * 2.4
    N = np.stack([-gx, -gy, nz], -1)
    N /= np.linalg.norm(N, axis=-1, keepdims=True) + 1e-6

    edge = cv2.GaussianBlur(np.abs(cv2.Laplacian(cv2.GaussianBlur(mask, (5, 5), 0),
                                                 cv2.CV_32F)), (5, 5), 0)
    edge = np.clip(edge * 6.0, 0, 1)
    warmrim = np.exp(-dist / (size * 0.014))
    a = a * (1 - edge[..., None] * 0.22)
    a = np.clip(a + warmrim[..., None] * np.array([1.0, 0.80, 0.50]) * 0.50, 0, 1)
    sil = np.exp(-(dist / (size * 0.004)) ** 2)
    a = a * (1 - sil[..., None] * 0.35) + \
        sil[..., None] * np.array([0.16, 0.10, 0.05]) * 0.9

    rgba = np.zeros((size, size, 4), np.float32)
    rgba[..., :3] = np.clip(a, 0, 1)
    rgba[..., 3] = mask
    return {"rgba": rgba, "mask": mask, "pc": to_u8(np.clip(a, 0, 1)),
            "height": h2, "normal": encode_normal(N)}


def build_diffusion_atlas(albedo: np.ndarray, material: str, size: int = 192,
                          seed: int = 21) -> Dict:
    """Atlas dict with the same shape/keys as pprlib.autotile
    build_transition_atlas, cut from one supplied periodic albedo."""
    tiles: Dict[str, Dict] = {}
    masks: Dict[str, np.ndarray] = {}
    for bits in range(8):
        masks[f"case_{bits:02d}"] = case_mask(size, bits, seed)
    for bits in range(8, 16):
        masks[f"case_{bits:02d}"] = 1.0 - masks[f"case_{bits ^ 15:02d}"]
    for bits in range(16):
        m = masks[f"case_{bits:02d}"]
        tiles[f"case_{bits:02d}"] = cut_tile(albedo, m, size)
    for kind in ("bridge", "blob"):
        m = custom_mask(size, kind, seed)
        tiles[kind] = cut_tile(albedo, m, size)
        masks[kind] = m
    return {"tiles": tiles, "masks": masks, "size": size,
            "material": material}
