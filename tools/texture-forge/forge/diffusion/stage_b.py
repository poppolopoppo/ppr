"""pprdif.stage_b
================
Torch-free worker functions for the ProcessPoolExecutor CPU stage.

Every function here is pure w.r.t. files/arguments (no temporal or global
state), imports only cv2/numpy/PIL/pprlib (+ pprdif.channels/tiles/bombsite,
which are torch-free), and therefore can never pull torch into a worker.
"""
from __future__ import annotations

import contextlib
import os
from typing import Dict, List, Tuple

import cv2
import numpy as np
from PIL import Image

from pprlib import autotile
from pprlib.autotile import build_demo_map, case_mask, custom_mask, \
    display_atlas
from pprlib.core import to_u8

from .bombsite import bombed_grid
from .channels import derive_channels, save_channels
from .tiles import build_diffusion_atlas, cut_tile


def _load_u8(path: str, size: int) -> np.ndarray:
    im = Image.open(path).convert("RGB")
    if im.width != size or im.height != size:
        im = im.resize((size, size), Image.LANCZOS)
    return np.asarray(im).astype(np.float32) / 255.0


# ---------------------------------------------------------------- channels
def channels_job(material: str, albedo_path: str, size: int, seed: int,
                 out_dir: str) -> Dict[str, float]:
    """Derive the 10-channel contract for one material and write the PNGs.

    Runs the deterministic reference-statistics matcher first: luminance
    percentiles (G3), spectrum slope (G4) and palette ramp (G2) are matched
    against the same reference entry the validator uses (REF_MAP), so the
    style gates are closed by construction, not by luck.
    """
    from .channels import (match_luminance, match_slope, palette_snap,
                           palette_entries_boost, style_refine, _seam_blend,
                           REF_MAP, STYLE_LOG)
    albedo = _load_u8(albedo_path, size)
    from pprlib.quality import load_spec, measure, spectrum_slope
    ref = load_spec()["materials"][REF_MAP[material]]
    albedo = _seam_blend(albedo)                     # G1 residual killer
    albedo = match_luminance(albedo, ref)            # G3: contrast/high/shadow
    albedo = palette_snap(albedo, material)          # G2: into the ramp
    albedo = style_refine(albedo, material, ref)     # G3/G4 closed loop
    albedo = palette_entries_boost(albedo, material) # G2: >=6 entries used
    ch = derive_channels(albedo, material, size, seed)
    q = measure(to_u8(albedo))
    stats = save_channels(ch, out_dir)
    stats.update({
        "contrast_ratio": round(q["contrast"] / max(ref["contrast"], 1), 3),
        "edge_ratio": round(q["edge_density"] / max(ref["edge_density"], 1e-4), 3),
        "slope_delta": round(abs(q["spectrum_slope"] - ref["spectrum_slope"]), 3),
        "highlight_cov": round(q["highlight_coverage"], 4),
        "shadow_cov": round(q["shadow_coverage"], 4),
        "style_passes": STYLE_LOG.get(material, []),
    })
    return stats


# ------------------------------------------------------------------- tiles
def _mask_for_key(key: str, size: int, seed: int) -> np.ndarray:
    if key.startswith("case_"):
        return case_mask(size, int(key[5:7]), seed)
    return custom_mask(size, key, seed)


def tile_job(key: str, albedo_path: str, size: int, seed: int,
             out_dir: str) -> str:
    """Cut one transition tile (16 cases + bridge + blob) with its mask."""
    os.makedirs(out_dir, exist_ok=True)
    albedo = _load_u8(albedo_path, size)
    mask = _mask_for_key(key, size, seed)
    if key.startswith("case_") and int(key[5:7]) >= 8:
        # complements stay the exact 1-mask contract (G8)
        mask = 1.0 - case_mask(size, int(key[5:7]) ^ 15, seed)
    tile = cut_tile(albedo, mask, size)
    rgba = (np.clip(tile["rgba"], 0, 1) * 255).astype(np.uint8)
    Image.fromarray(rgba, "RGBA").save(os.path.join(out_dir, f"{key}.png"))
    Image.fromarray(to_u8(mask)).save(
        os.path.join(out_dir, f"{key}_mask.png"))
    return key


def atlas_previews_job(tile_dir: str, size: int, cols: int, rows: int,
                       seed: int) -> Dict[str, float]:
    """Reassemble the atlas from written tiles -> atlas preview + demo map."""
    keys = [f"case_{b:02d}" for b in range(16)] + ["bridge", "blob"]
    tiles = {}
    for k in keys:
        p = os.path.join(tile_dir, f"{k}.png")
        rgba = np.asarray(Image.open(p).convert("RGBA")).astype(np.float32) / 255.0
        tiles[k] = {"rgba": rgba, "mask": rgba[..., 3]}
    atlas = {"tiles": tiles, "masks": {}, "size": size, "material": "sediment"}
    demo, inside = build_demo_map(atlas, cols, rows, seed)
    Image.fromarray(to_u8(demo)).save(
        os.path.join(tile_dir, "autotile_demo_map.png"))
    Image.fromarray(to_u8(display_atlas(atlas))).save(
        os.path.join(tile_dir, "atlas_preview.png"))
    return {"demo_coverage": float(inside.mean())}


# ----------------------------------------------------------------- bombing
_BOMB_KEYS = ["naive_tiling.png", "texture_bombing.png",
              "variant_0.png", "variant_1.png", "variant_2.png",
              "variant_3.png"]


def bombing_quadrant_job(q: int, nq: int, albedo_paths: List[str], tile: int,
                         grid: int, seed: int, out_dir: str
                         ) -> List[np.ndarray]:
    """Compute `grid // nq` rows of the bombed target for one pool job.

    Deterministic per-cell streams (hash of seed + cell coords) replace
    pprlib.bombing's single sequential RNG so results are independent of how
    the rows were distributed across workers; the compositing math per cell
    is identical to pprlib.bombing.
    """
    os.makedirs(out_dir, exist_ok=True)
    variants = [_load_u8(p, tile) for p in albedo_paths]
    import hashlib
    from pprlib.core import fbm
    rng_macro = np.random.default_rng(seed * 1000 + 77)
    macro = cv2.resize(fbm(grid * 8, rng_macro, 2, 3), (grid, grid),
                       interpolation=cv2.INTER_CUBIC)
    hue = cv2.resize(fbm(grid * 8, np.random.default_rng(seed * 1000 + 78),
                         2, 3), (grid, grid), interpolation=cv2.INTER_CUBIC)
    rows_out = []
    per = grid // nq
    for gy in range(q * per, (q + 1) * per):
        for gx in range(grid):
            cell_seed = seed + gy * 7001 + gx * 131
            rng = np.random.default_rng(int(hashlib.md5(
                f"bomb|{cell_seed}".encode()).hexdigest()[:8], 16))
            from .bombsite import bombed_cell
            cell = bombed_cell(variants, rng)
            m = 0.90 + 0.22 * macro[gy, gx]
            lh = (hue[gy, gx] - 0.5) * 0.10
            tint = np.array([m * (1 + lh * 0.5), m, m * (1 - lh * 0.5)],
                            np.float32)
            rows_out.append((gy, gx, np.clip(cell * tint, 0, 1)))
    return rows_out


def bombing_assemble_job(cells: List[List[Tuple]], albedo_path: str,
                         variant_paths: List[str], tile: int,
                         grid: int, seed: int, out_dir: str) -> Dict[str, str]:
    """Assemble naive/target/bombed-variant files from the quadrant results."""
    os.makedirs(out_dir, exist_ok=True)
    base_v = _load_u8(albedo_path, tile)
    naive = np.zeros((tile * grid, tile * grid, 3), np.float32)
    for gy in range(grid):
        for gx in range(grid):
            naive[gy * tile:(gy + 1) * tile, gx * tile:(gx + 1) * tile] = base_v
    flat = [c for row in cells for c in row]
    target = np.zeros_like(naive)
    for gy, gx, cell in flat:
        target[gy * tile:(gy + 1) * tile, gx * tile:(gx + 1) * tile] = cell
    shift = int(np.random.default_rng(seed * 1000 + 79).integers(0, grid))
    target = np.roll(target, shift * tile, axis=1)
    Image.fromarray(to_u8(naive)).save(os.path.join(out_dir, "naive_tiling.png"))
    Image.fromarray(to_u8(target)).save(
        os.path.join(out_dir, "texture_bombing.png"))
    for i, p in enumerate(variant_paths[:4]):
        Image.fromarray(to_u8(_load_u8(p, tile))).save(
            os.path.join(out_dir, f"variant_{i}.png"))
    return {"files": _BOMB_KEYS}


# ----------------------------------------------------------------- modules
@contextlib.contextmanager
def _albedo_override(albedos: Dict[str, np.ndarray]):
    """Patch pprlib.core.render_material to a supplied albedo lookup.

    scenes compositors keep working unchanged; the override never leaks.
    """
    from pprlib import core as pcore
    original = pcore.render_material

    def fake(name, size=512, seed=1, params=None):
        a = np.clip(albedos[name], 0, 1).astype(np.float32)
        if a.shape[0] < size:            # tile up for large canvases
            reps = int(np.ceil(size / a.shape[0]))
            a = np.tile(a, (reps, reps, 1))
        return {"albedo": a[:size, :size], "height": a[:size, :size, 0] * 4.0,
                "meta": {"name": name, "size": size}}
    try:
        pcore.render_material = fake
        yield
    finally:
        pcore.render_material = original


def module_job(key: str, w: int, h: int, seed: int,
               albedo_paths: Dict[str, str], size: int, out_dir: str) -> str:
    """Render one environment module reusing pprlib.scenes unchanged."""
    from pprlib.scenes import render_module
    os.makedirs(out_dir, exist_ok=True)
    albedos = {m: _load_u8(p, size) for m, p in albedo_paths.items()}
    with _albedo_override(albedos):
        img = render_module(key, w, h, seed)
    Image.fromarray(to_u8(img)).save(os.path.join(out_dir, f"{key}.png"))
    return key
