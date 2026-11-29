"""
pprlib.autotile
===============
16-case marching-squares transition set (+ thin bridge / isolated blob),
rendered from the material forge with organic, complement-exact masks.

Mask rule (4-neighbour Wang bits N=1 E=2 S=4 W=8):
    corner TL/TR/BR/BL = 1 if either adjacent edge is solid.
The bilinear corner field is perturbed by a tapered seamless noise field, so
the contour wiggles inside the tile but the mask on the tile border equals the
corner value exactly. Feeding bits ~= B yields mask 1-mask, so complementary
cases tile with zero overlap.
"""
from __future__ import annotations

from typing import Dict, List, Tuple

import cv2
import numpy as np

from .core import (MATERIAL_SPECS, PALETTE_RGB, fbm, render_material,
                   smoothstep, to_u8, encode_normal, encode_gray)

CASE_NAMES = {
    0: "Empty (outside)",
    1: "Outer corner (convex)",
    2: "Outer corner (convex)",
    3: "Top edge",
    4: "Outer corner (convex)",
    5: "Diagonal bridge",
    6: "Right edge",
    7: "Inner corner (concave)",
    8: "Outer corner (convex)",
    9: "Left edge",
    10: "Diagonal bridge",
    11: "Inner corner (concave)",
    12: "Bottom edge",
    13: "Inner corner (concave)",
    14: "Inner corner (concave)",
    15: "Full solid (inside)",
}


def corner_values(bits: int) -> Tuple[float, float, float, float]:
    """Bits are the four marching-squares corners: TL=1 TR=2 BR=4 BL=8."""
    return (1.0 if bits & 1 else 0.0, 1.0 if bits & 2 else 0.0,
            1.0 if bits & 4 else 0.0, 1.0 if bits & 8 else 0.0)


def edge_taper(size: int, width: float = 0.16) -> np.ndarray:
    x = np.arange(size, dtype=np.float32) / size
    e = np.minimum(np.minimum(x, 1 - x), 1.0)
    taper_x = smoothstep(0.0, width, e)
    taper_y = smoothstep(0.0, width, np.minimum(np.minimum(
        np.arange(size, dtype=np.float32) / size,
        1 - np.arange(size, dtype=np.float32) / size), 1.0))
    return np.minimum(taper_x[None, :], taper_y[:, None]).astype(np.float32)


def case_mask(size: int, bits: int, seed: int = 5,
              noise_amp: float = 0.40) -> np.ndarray:
    rng = np.random.default_rng(seed)
    tl, tr, br, bl = corner_values(bits)
    y = np.arange(size, dtype=np.float32)[:, None] / size
    x = np.arange(size, dtype=np.float32)[None, :] / size
    f = (tl * (1 - x) * (1 - y) + tr * x * (1 - y) +
         br * x * y + bl * (1 - x) * y)
    n = fbm(size, rng, 4, 5) - 0.5
    # pebble-scale bumps make the silhouette read as a pile, not a cut line
    n2 = fbm(size, rng, 9, 2) - 0.5
    tap = edge_taper(size, 0.20)
    f = f + (n * noise_amp + n2 * 0.30) * tap
    m = smoothstep(0.5 - 0.040, 0.5 + 0.040, f)
    return m.astype(np.float32)


def custom_mask(size: int, kind: str, seed: int = 11) -> np.ndarray:
    rng = np.random.default_rng(seed)
    y = np.arange(size, dtype=np.float32)[:, None] / size
    x = np.arange(size, dtype=np.float32)[None, :] / size
    n = fbm(size, rng, 3, 4) - 0.5
    if kind == "bridge":
        # narrow horizontal land bridge, open top and bottom
        d = np.abs(y - 0.5) - (0.17 + 0.06 * (fbm(size, rng, 5, 3) - 0.5))
        d = d + n * 0.10 * edge_taper(size, 0.12)
        m = smoothstep(0.012, -0.012, d)
    else:  # blob / pillar island
        d = np.sqrt(((x - 0.5) / 0.34) ** 2 + ((y - 0.53) / 0.31) ** 2)
        d = d + n * 0.40
        m = smoothstep(1.0, 0.94, d)
    return np.clip(m, 0, 1).astype(np.float32)


def _tile_from_material(name: str, size: int, seed: int,
                        mask: np.ndarray) -> Dict[str, np.ndarray]:
    mat = render_material(name, size, seed)
    a = mat["albedo"].copy()
    h = mat["height"]

    # pile lip: ramp height down to the silhouette, add a soft contact rim
    mb = (mask > 0.5).astype(np.uint8)
    dist = cv2.distanceTransform(mb, cv2.DIST_L2, 5)
    lip = smoothstep(0.0, size * 0.075, dist)
    h2 = h * (0.25 + 0.75 * lip) + lip * 3.0

    # recompute normal from the cut height for a believable bevelled edge
    gx = (np.roll(h2, -1, 1) - np.roll(h2, 1, 1)) * 0.5
    gy = (np.roll(h2, -1, 0) - np.roll(h2, 1, 0)) * 0.5
    nz = np.ones_like(gx) * 2.4
    N = np.stack([-gx, -gy, nz], -1)
    N /= np.linalg.norm(N, axis=-1, keepdims=True) + 1e-6

    # light the cut lip: warm rim along the whole silhouette, dark contact line
    edge = cv2.GaussianBlur(np.abs(cv2.Laplacian(cv2.GaussianBlur(mask, (5, 5), 0),
                                                 cv2.CV_32F)), (5, 5), 0)
    edge = np.clip(edge * 6.0, 0, 1)
    warmrim = np.exp(-dist / (size * 0.014))
    a = a * (1 - edge[..., None] * 0.22)
    a = np.clip(a + warmrim[..., None] * np.array([1.0, 0.80, 0.50]) * 0.50, 0, 1)
    # dark silhouette line so the pile separates from the void
    sil = np.exp(-(dist / (size * 0.004)) ** 2)
    a = a * (1 - sil[..., None] * 0.35) + \
        sil[..., None] * np.array([0.16, 0.10, 0.05]) * 0.9

    rgba = np.zeros((size, size, 4), np.float32)
    rgba[..., :3] = np.clip(a, 0, 1)
    rgba[..., 3] = mask
    return {"rgba": rgba, "mask": mask, "pc": to_u8(np.clip(a, 0, 1)),
            "height": h2, "normal": encode_normal(N), "mat": mat}


def build_transition_atlas(material: str = "sediment", size: int = 192,
                           seed: int = 21) -> Dict:
    tiles: Dict[str, Dict] = {}
    masks: Dict[str, np.ndarray] = {}
    # generate only the 8 canonical masks; complements are exact 1-mask
    for bits in range(8):
        masks[f"case_{bits:02d}"] = case_mask(size, bits, seed)
    for bits in range(8, 16):
        masks[f"case_{bits:02d}"] = 1.0 - masks[f"case_{bits ^ 15:02d}"]
    for bits in range(16):
        m = masks[f"case_{bits:02d}"]
        tiles[f"case_{bits:02d}"] = _tile_from_material(material, size, seed + bits + 3, m)
    for kind in ("bridge", "blob"):
        m = custom_mask(size, kind, seed)
        tiles[kind] = _tile_from_material(material, size, seed + 77, m)
        masks[kind] = m
    return {"tiles": tiles, "masks": masks, "size": size, "material": material}


def tile_bits(inside: np.ndarray, x: int, y: int) -> int:
    """Corner bits sampled from the four map cells sharing each tile corner."""
    h, w = inside.shape
    bits = 0
    if inside[(y - 1) % h, (x - 1) % w]:
        bits |= 1   # TL
    if inside[(y - 1) % h, x % w]:
        bits |= 2   # TR
    if inside[y % h, x % w]:
        bits |= 4   # BR
    if inside[y % h, (x - 1) % w]:
        bits |= 8   # BL
    return bits


def build_demo_map(atlas: Dict, cols: int = 22, rows: int = 12,
                   seed: int = 42) -> Tuple[np.ndarray, np.ndarray]:
    rng = np.random.default_rng(seed)
    f = fbm(max(cols, rows) * 8, rng, 2, 4)
    f = cv2.resize(f, (cols, rows), interpolation=cv2.INTER_CUBIC)
    inside = f > np.percentile(f, 42)
    size = atlas["size"]
    out = np.zeros((rows * size, cols * size, 3), np.float32)
    for r in range(rows):
        for c in range(cols):
            bits = tile_bits(inside, c, r)
            key = f"case_{bits:02d}"
            tile = atlas["tiles"][key]
            rgba = tile["rgba"]
            a = rgba[..., 3:4]
            out[r * size:(r + 1) * size, c * size:(c + 1) * size] = (
                out[r * size:(r + 1) * size, c * size:(c + 1) * size] * (1 - a) +
                rgba[..., :3] * a)
    return out, inside


def display_atlas(atlas: Dict, cols: int = 6, pad: int = 8,
                  bg=(24, 30, 42)) -> np.ndarray:
    size = atlas["size"]
    keys = [f"case_{b:02d}" for b in range(16)] + ["bridge", "blob"]
    rows = int(np.ceil(len(keys) / cols))
    W = cols * size + (cols + 1) * pad
    H = rows * size + (rows + 1) * pad
    out = np.ones((H, W, 3), np.float32) * (np.array(bg, np.float32) / 255.0)
    for i, k in enumerate(keys):
        r, c = divmod(i, cols)
        tile = atlas["tiles"][k]["rgba"]
        x0 = pad + c * (size + pad)
        y0 = pad + r * (size + pad)
        a = tile[..., 3:4]
        out[y0:y0 + size, x0:x0 + size] = (
            out[y0:y0 + size, x0:x0 + size] * (1 - a) + tile[..., :3] * a)
    return out
