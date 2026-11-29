#!/usr/bin/env python3
"""
ppr_export_stylized.py — build the stylized worldgen pack for the ppr game
=========================================================================
Turns the diffusion tileset output (output_diff/, + a few new sheet-3 anchor
families generated on the spot) into a complete, standalone game asset pack at
/home/bek/Projects/ppr/assets/worldgen/stylized:

  * every terrain colour + normal texture is generated through the pipeline:
    diffusion family anchor -> deterministic micro-variant pick + structural
    technique -> palette / luminance / chroma retint toward the game
    material's colour -> procedural wear & tear -> GPU img2img
    augmentation (best of N seeds; luminance, chroma and detail contracts)
    -> de-light / flatten to base colour -> 256x256 (or 512 for backgrounds)
  * normal maps are derived from the detailed pre-flatten albedo (height ->
    normal, the same chain that closed G5/G6 in output_diff) so the relief
    lost by flattening stays in the realtime lighting channels
  * all TOML descriptors, elements, biomes, worlds etc. are cloned verbatim
    from the default pack (same local asset names -> all references keep
    resolving inside the new pack); pack_id becomes `ppr.stylized`
  * material [appearance].color_rgba is rewritten to the generated texture's
    mean so UI swatches match the visuals
  * backgrounds keep the default alpha stencil but get fresh diffusion RGB

Validation: `app.game --validate-worldgen --worldgen-root=<pack>` CPU-only.

Usage:
    .venv/bin/python ppr_export_stylized.py            # anchors (GPU) + export
    .venv/bin/python ppr_export_stylized.py --no-gpu   # reuse cached anchors
"""
from __future__ import annotations

import argparse
import colorsys
import hashlib
import json
import os
import re
import shutil
import time
from typing import Dict, List, Optional, Tuple

import numpy as np
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
sys_path = os.environ.get("PYTHONPATH", "")
if os.path.join(HERE, "pprdif") not in sys_path:
    pass

GAME = "/home/bek/Projects/ppr/assets/worldgen"
DEFAULT = os.path.join(GAME, "default")
PACK = os.path.join(GAME, "stylized")
OUT = os.path.join(HERE, "output_stylized")
ANCHORS = os.path.join(OUT, "anchors")

# Shipped terrain/sidecar tile size.  v11 doubles the v10 128px tiles; the
# diffusion source and backgrounds stay at their native resolutions.
TEX_SIZE = 256

MASTER7 = {"sediment", "clay", "dark_rock", "metal_ore", "crystal",
           "cavern", "water"}

# new anchor families from the sheet-3 art direction
NEW_FAMILIES = {
    "muck": {
        "src": "sediment",
        "palette": ["#2B4438", "#537354", "#79A986", "#12312B"],
        "subject": "dark sludge bed of clustered round moss-green pebbles, "
                   "wet sheen, dense small stones",
    },
    "refined_carbon": {
        "src": "dark_rock",
        "palette": ["#23252E", "#34363F", "#4A4D54", "#16181D"],
        "subject": "shattered graphite carbon bed, sharp flaky dark petals "
                   "with charcoal dust",
    },
    "rusted_ore": {
        "src": "metal_ore",
        "palette": ["#6A4A44", "#9A5C3A", "#C17F46", "#3E2B26"],
        "subject": "rusty orange iron-stained rock chunks, weathered pitted "
                   "ore with ochre crust",
    },
    "halite": {
        "src": "crystal",
        "palette": ["#9BA3B6", "#C9CDD8", "#EDF1F6", "#6C7385"],
        "subject": "pale cubic salt crystal clusters on dark bed, translucent "
                   "glowing cubes",
    },
}

# game material -> renderer family
GASES = ["oxygen", "hydrogen", "natural_gas", "chlorine", "steam",
         "carbon_dioxide", "polluted_oxygen"]
FAMILY_OF: Dict[str, str] = {}
for n in ["sandstone", "sand", "chalk", "calcite", "conglomerate", "breccia",
          "dirt", "dolomite", "gypsum", "limestone", "pebbles", "pumice",
          "tuff", "masonry", "regolith", "phosphorite"]:
    FAMILY_OF[n] = "sediment"
for n in ["clay", "laterite"]:
    FAMILY_OF[n] = "clay"
for n in ["basalt", "bedrock", "gneiss", "granite", "shale", "ash",
          "wolframite", "copper_ore", "iron_ore", "uranium_ore", "autunite",
          # the gems are minerals in the same dark rock as the ores (v15):
          # their host is the rock, the crystal is the deposit
          "crystal", "diamond", "emerald", "fluorite", "azurite", "ruby",
          "clear_quartz", "sulfur"]:
    FAMILY_OF[n] = "dark_rock"
for n in ["coal", "obsidian"]:
    FAMILY_OF[n] = "refined_carbon"
# only the authored metal surfaces remain here: the five glow-metal ORES use
# the cavity-vein model on a shared dark_rock host, so their vein network is
# derived from the rock's own crevices
for n in ["aluminum", "copper", "iron"]:
    FAMILY_OF[n] = "metal_ore"
FAMILY_OF["rust"] = "rusted_ore"
for n in ["glass"]:
    FAMILY_OF[n] = "crystal"
for n in ["salt", "snow", "ice", "anhydrite", "polluted_ice"]:
    FAMILY_OF[n] = "halite"
for n in ["water", "polluted_water", "brine", "crude_oil", "magma"]:
    FAMILY_OF[n] = "water"
for n in ["algae", "slime"]:
    FAMILY_OF[n] = "muck"
for n in GASES:
    FAMILY_OF[n] = "cavern"

AUTHORED_SURFACES = {"masonry", "aluminum", "copper", "iron", "glass"}
FAMILY_OF["masonry"] = "manufactured"

SHOWCASE = ["showcase_housing", "showcase_pipe_horizontal",
            "showcase_pipe_vertical", "showcase_tread"]

# pbr channel sidecars: emissive class per game material
#   0        -> black emissive map
#   >0       -> glow weight in the same units-ish as [appearance].emissive_strength
EMISSIVE_CLASS: Dict[str, float] = {
    "magma": 3.0, "water": 1.0, "polluted_water": 0.55, "brine": 0.4,
    "crystal": 0.85, "diamond": 0.7, "ruby": 0.6, "emerald": 0.6,
    "clear_quartz": 0.5, "fluorite": 0.5, "azurite": 0.5, "glass": 0.25,
    "crude_oil": 0.12,
}
GLOW_METALS = {"copper_ore", "iron_ore", "uranium_ore", "autunite", "wolframite"}

# structural detail techniques (torch-free, wrap-safe) — variety across the
# pack instead of one pebble shaper
TECHNIQUE = {
    "grit": ["sand", "dirt", "regolith", "ash", "sandstone_detail",
             "gypsum", "phosphorite"],
    "shatter": ["basalt", "bedrock", "gneiss", "granite", "wolframite",
                "breccia", "conglomerate", "copper", "copper_ore", "iron",
                "iron_ore", "uranium_ore", "aluminum", "autunite", "rust",
                # the gems' HOST is rock, so they take the rock structure;
                # the crystals themselves are modelled by the gem primitive
                "crystal", "diamond", "emerald", "fluorite", "azurite",
                "ruby", "clear_quartz", "sulfur"],
    "flakes": ["shale", "coal", "obsidian"],
    "bubbles": ["algae", "slime", "magma", "crude_oil"],
    "billows": list(GASES),
    "glint": ["salt", "snow", "ice", "anhydrite"],
}


def technique_of(name: str) -> str:
    if name in AUTHORED_SURFACES:
        return "authored"
    for tech, names in TECHNIQUE.items():
        if name in names:
            return tech
    return "pebble"


def _toroidal_site_distance(p: np.ndarray, sites: np.ndarray,
                            size: int) -> np.ndarray:
    """Distance from grid points p (HxWxy float) to sites (HxWx2), wrap-aware."""
    d = np.abs(p - sites)
    d = np.minimum(d, size - d)
    return np.sqrt(d[..., 0] ** 2 + d[..., 1] ** 2)


def _voronoi_fields(size: int, rng: np.random.Generator, cells: int,
                    stretch: float = 1.0) -> Tuple[np.ndarray, np.ndarray]:
    """Periodic jittered-grid Voronoi: (d2-d1) crack band + per-cell value."""
    coords = np.stack(np.meshgrid(np.arange(size), np.arange(size),
                                  indexing="ij"), -1).astype(np.float32)
    jit = rng.random((cells, cells, 2)).astype(np.float32)
    cell_w = size / cells
    site_of_cell = ((np.stack(np.meshgrid(np.arange(cells),
                                          np.arange(cells), indexing="ij"),
                              -1) + jit) * cell_w).astype(np.float32)
    ci = np.clip((coords[..., 0] // cell_w).astype(int) % cells, 0, cells - 1)
    cj = np.clip((coords[..., 1] // cell_w).astype(int) % cells, 0, cells - 1)
    d_all = np.full((size, size, 9), 1e9, np.float32)
    val9 = np.zeros((size, size, 9), np.float32)
    cell_val = rng.random((cells, cells)).astype(np.float32)
    for k, (di, dj) in enumerate([(i, j) for i in (-1, 0, 1)
                                  for j in (-1, 0, 1)]):
        sn = site_of_cell[(ci + di) % cells, (cj + dj) % cells]
        vn = cell_val[(ci + di) % cells, (cj + dj) % cells]
        p = coords.copy()
        p[..., 1] *= stretch                   # elongated cells for flakes
        sn2 = sn.copy()
        sn2[..., 1] *= stretch
        d_all[..., k] = _toroidal_site_distance(p, sn2, size)
        val9[..., k] = vn
    order = np.argsort(d_all, axis=-1)
    d1 = np.take_along_axis(d_all, order[..., :1], -1)[..., 0]
    d2 = np.take_along_axis(d_all, order[..., 1:2], -1)[..., 0]
    v1 = np.take_along_axis(val9, order[..., :1], -1)[..., 0]
    return d2 - d1, v1


def vary_structure(src: np.ndarray, name: str) -> np.ndarray:
    """Structural relief variety per technique, wrap-safe, pre-retint.

    Operates on luminance (chroma preserved), so the style-preserving
    retint downstream keeps the new relief. Techniques: grit (high-freq
    grain + speckle), shatter (angular voronoi crack network), flakes
    (elongated overlapping petal plates), bubbles (round domes), billows
    (domain-warped gas volume + mist striations), glint (faint crystal
    facets over the GPU anchor) — pebble family stays unchanged.
    """
    from pprdif.channels import _lum, _wrap_gauss_np
    tech = technique_of(name)
    rng = np.random.default_rng(h32(name) ^ 0x7EC4)
    # toroidal domain warp: every material gets its own mild phase/frequency
    # so family-mates that hit the same anchor variant still diverge
    import cv2 as _cv
    S = src.shape[0]
    yy, xx = np.mgrid[0:S, 0:S].astype(np.float32)
    A1, A2 = float(rng.uniform(5, 14)), float(rng.uniform(5, 14))
    f1 = float(rng.uniform(1.2, 2.8))
    f2 = float(rng.uniform(1.2, 2.8))
    p1, p2 = float(rng.uniform(0, 6.3)), float(rng.uniform(0, 6.3))
    mx = ((xx + A1 * np.sin(2 * np.pi * f1 * yy / S + p1)) % S)
    my = ((yy + A2 * np.sin(2 * np.pi * f2 * xx / S + p2)) % S)
    src = _cv.remap((np.clip(src, 0, 1) * 255).astype(np.uint8), mx, my,
                    _cv.INTER_LINEAR, borderMode=_cv.BORDER_WRAP
                    ).astype(np.float32) / 255.0
    if tech == "pebble":
        return src
    size = src.shape[0]
    l = _lum(src)
    out = None
    if tech == "grit":
        s1 = float(rng.uniform(0.9, 1.5))
        s2 = float(rng.uniform(4.0, 6.5))
        fine = rng.random((size, size)).astype(np.float32)
        fine = _wrap_gauss_np(fine, s1) - _wrap_gauss_np(fine, s2)
        speck = _wrap_gauss_np((rng.random((size, size)) > 0.994
                                ).astype(np.float32), 1.0)
        l2 = l * (0.88 + 0.30 * (fine - fine.min()) /
                  max(fine.max() - fine.min(), 1e-6)) - 0.10 * speck
    elif tech == "shatter":
        band, cellv = _voronoi_fields(size, rng, int(rng.integers(6, 13)))
        crack = np.exp(-np.square(band) / (2 * 2.2 ** 2))
        facet = 0.88 + 0.20 * cellv
        l2 = l * facet * (1.0 - 0.38 * crack) + 0.02
    elif tech == "flakes":
        band, cellv = _voronoi_fields(size, rng, int(rng.integers(8, 14)),
                                      stretch=float(rng.uniform(1.6, 2.5)))
        edge = np.exp(-np.square(band) / (2 * 1.6 ** 2))
        tilt = np.clip(l - _wrap_gauss_np(l, 8.0), -0.2, 0.2)
        l2 = (l * (0.84 + 0.26 * cellv) +
              0.16 * tilt * cellv * 2.0) * (1.0 - 0.30 * edge) + 0.02
    elif tech == "bubbles":
        yy, xx = np.mgrid[0:size, 0:size].astype(np.float32)
        dome = np.zeros((size, size), np.float32)
        n_domes = int(rng.integers(70, 150))
        for _ in range(n_domes):
            r = float(rng.uniform(8, 34))
            cy, cx = float(rng.uniform(0, size)), float(rng.uniform(0, size))
            dy = np.abs(yy - cy)
            dy = np.minimum(dy, size - dy)
            dx = np.abs(xx - cx)
            dx = np.minimum(dx, size - dx)
            t = np.clip(1.0 - np.sqrt(dx * dx + dy * dy) / r, 0, 1)
            dome = np.maximum(dome, np.sqrt(t))
        l2 = l * (0.60 + 0.52 * dome)
    elif tech == "billows":
        # gas volume: domain-warped low-frequency billows + fine mist
        # striations. Seeded per material so gas family-mates no longer share
        # one smooth cavern anchor (hydrogen/polluted_oxygen hit |corr| 0.915).
        from pprlib.core import fbm
        base = fbm(size, rng, int(rng.integers(3, 7)),
                   int(rng.integers(3, 5)))
        b = (base - base.min()) / max(base.max() - base.min(), 1e-6)
        A = float(rng.uniform(10.0, 26.0))
        fr = float(rng.uniform(1.2, 2.8))
        ph = float(rng.uniform(0, 2 * np.pi))
        wx = (xx + A * np.sin(2 * np.pi * fr * yy / size + ph)) % size
        wy = (yy + A * np.cos(2 * np.pi * fr * xx / size - ph)) % size
        b = _cv.remap(b.astype(np.float32), wx, wy, _cv.INTER_LINEAR,
                      borderMode=_cv.BORDER_WRAP)
        th = float(rng.uniform(0, np.pi))
        rr = xx * np.cos(th) + yy * np.sin(th)
        stri = 0.5 + 0.5 * np.sin(
            2 * np.pi * float(rng.uniform(9, 20)) * rr / size
            + float(rng.uniform(0, 2 * np.pi)))
        l2 = l * (0.72 + 0.50 * np.clip(b, 0, 1) + 0.10 * (stri - 0.5))
    elif tech == "facet":
        # gem-grade faceting: a few large, flat Voronoi planes (heavy
        # facetting, like a cut gem) with sharp inter-facet seams and a
        # secondary fracture network inside each plane.  Runs on luminance
        # pre-retint so the facet relief survives colour matching and feeds
        # the derived height/normal/AO chain.
        n_facets = int(rng.integers(4, 8))
        band, cellv = _voronoi_fields(
            size, rng, n_facets, stretch=float(rng.uniform(1.0, 1.8)))
        seam = np.exp(-np.square(band) / (2 * 1.7 ** 2))
        plane = 0.66 + 0.52 * cellv                  # flat facet brightness
        band2, cellv2 = _voronoi_fields(
            size, rng, int(rng.integers(9, 16)),
            stretch=float(rng.uniform(0.8, 1.6)))
        fracture = np.exp(-np.square(band2) / (2 * 0.9 ** 2))
        l2 = (l * plane * (1.0 - 0.34 * seam) *
              (1.0 - 0.20 * fracture * (0.4 + 0.6 * cellv2)))
        # polished glints on the highest facet planes
        l2 = np.clip(l2 + 0.06 * np.clip((cellv - 0.72) * 3.0, 0, 1), 0, 1)
    else:  # glint — crystal-class materials: keep the GPU anchor structure
        # (no procedural replacement) and add faint rotated-facet glints
        band0, cellv0 = _voronoi_fields(size, rng, int(rng.integers(9, 15)),
                                        stretch=float(rng.uniform(0.8, 1.9)))
        facet = np.exp(-np.square(band0) / (2 * 2.4 ** 2))
        glint = np.clip((cellv0 - 0.72) * 3.4, 0, 1)
        l2 = l * (1.0 + 0.22 * glint) * (1.0 - 0.10 * facet)
    out = np.clip(src * (l2 / np.maximum(l, 1e-3))[..., None], 0, 1)
    return _wrap_gauss_np(out, 0.6) * 0.35 + out * 0.65


def h32(name: str) -> int:
    return int(hashlib.md5(name.encode()).hexdigest()[:8], 16)


def load_rgb(p: str) -> np.ndarray:
    return np.asarray(Image.open(p).convert("RGB")).astype(np.float32) / 255.0


# --------------------------------------------------------------------------
# colour shaping (all torch-free, wrap-safe — shared with channels.py)
# --------------------------------------------------------------------------
def hsv(img: np.ndarray) -> Tuple[np.ndarray, np.ndarray, np.ndarray]:
    """img RGB float[0,1] -> H in real radians [0, 2pi), S, V in [0,1].

    OpenCV stores H as degrees/2 on the uint8 path; normalise to radians.
    """
    import cv2
    imgu = (np.clip(img, 0, 1) * 255).astype(np.uint8)
    hsv = cv2.cvtColor(imgu, cv2.COLOR_RGB2HSV).astype(np.float32)
    h = (hsv[..., 0] * (2.0 * np.pi / 180.0)) % (2 * np.pi)
    return h, hsv[..., 1] / 255, hsv[..., 2] / 255


def hsv_merge(h: np.ndarray, s: np.ndarray, v: np.ndarray) -> np.ndarray:
    import cv2
    img = np.stack([
        (np.asarray(h, np.float32) * (180.0 / (2 * np.pi))) % 180,
        np.clip(s, 0, 1) * 255,
        np.clip(v, 0, 1) * 255], -1).astype(np.uint8)
    return cv2.cvtColor(img, cv2.COLOR_HSV2RGB).astype(np.float32) / 255


def srgb_to_lab_lut(rgb: np.ndarray) -> np.ndarray:
    """Nearest-chip lookup table: rgb Nx3 -> Lab Nx3 (pprlib 8-bit path)."""
    from pprlib.quality import srgb_to_lab
    return srgb_to_lab(np.clip(rgb, 0, 255))


def chips_lab(hexlist: List[str]) -> np.ndarray:
    return srgb_to_lab_lut(np.array([[
        int(h[i:i + 2], 16) for i in (1, 3, 5)] for h in hexlist],
        np.float32))


def hex_mean(hx: str) -> np.ndarray:
    return np.array([int(hx[i:i + 2], 16) for i in (1, 3, 5)], np.float32)


def _chip_scale(hx: str, factor: float) -> str:
    """Scale a chip's value without per-channel clipping (which would skew
    hue): clamp the factor to the brightest channel so the ramp stays on the
    material's hue line."""
    rgb = hex_mean(hx)
    k = min(float(factor), 255.0 / max(float(rgb.max()), 1.0))
    return "#" + "".join(
        f"{max(0, min(255, int(round(v * k)))):02X}" for v in rgb)


def retint(src: np.ndarray, target_hex: str, chips: List[str],
           lum_scale: Optional[float] = None,
           lum_abs: bool = False, seed_key: str = "") -> np.ndarray:
    """Style-preserving recolour toward one game colour + its chip ramp.

    Hue: blend the family hue distribution toward the target hue (keeps
    per-stone variation). Saturation: rescaled by sat-ratio. Lightness:
    family luminance percentiles scaled by target/family mean (relative
    brightness identity). Off-palette highlights snap in Lab distance to
    the nearest chip's RGB for ramp coherence.
    `lum_abs`: remap lightness so the *median* lands on the target
    brightness (used for the soft gas volumes, whose family anchor is
    inherently dark).
    """
    from pprdif.channels import _lum, _seam_blend, _wrap_gauss_np
    t = hex_mean(target_hex)
    tl = t.mean() / 255.0
    h, s, v = hsv(src)
    fam_l = _lum(src)
    fam_mean = float(fam_l.mean())
    if lum_abs:
        p50 = max(float(np.percentile(fam_l, 50)), 1e-3)
        scale = float(np.clip(tl / p50, 0.4, 6.0))
    else:
        scale = lum_scale if lum_scale is not None else (
            tl / max(fam_mean, 1e-3))
        scale = float(np.clip(scale, 0.5, 2.2))
    tl_scaled = np.percentile(fam_l, np.array(
        [5, 10, 25, 50, 75, 90, 95])) * scale
    tl_scaled = np.clip(tl_scaled, 0, 1)

    # target hue/sat
    th, ts, _ = hsv((t / 255.0)[None, None, :].astype(np.float32))
    th, ts = float(th[0, 0]), float(ts[0, 0])
    fam_s = float(np.median(s))
    # hue: target hue + truncated family hue-deviation (stones vary around
    # the target hue family instead of lerping across other hue families)
    medh = float(np.median(h))
    dh = ((h - medh + np.pi) % (2 * np.pi)) - np.pi     # shortest arc [-pi,pi)
    h_new = (th + np.clip(dh * 0.30, -0.9, 0.9)) % (2 * np.pi)
    s_new = np.clip(s * np.clip(ts / max(fam_s, 0.03), 0.5, 2.4), 0, 1)
    out = hsv_merge(h_new, s_new, np.clip(fam_l * 255, 0, 255) / 255)
    # luminance percentile mapping onto scaled family anchors
    cur = _lum(out)
    lut = np.interp(np.linspace(0, 1, 256),
                    np.percentile(cur, [5, 10, 25, 50, 75, 90, 95]),
                    tl_scaled)
    tgt = lut[np.clip((cur * 255).astype(np.int32), 0, 255)]
    out = np.clip(out * (tgt / np.maximum(cur, 1e-3))[..., None], 0, 1)

    # nearest-chip snap (Lab distance, RGB blend target)
    ramp = chips_lab(chips)
    lab = srgb_to_lab_lut(out * 255.0).reshape(-1, 3)
    d2 = ((lab[:, None, :] - ramp[None, :, :]) ** 2).sum(-1)
    pull = (d2.min(-1) > 24 * 24) * 0.55
    chip_rgb = np.array([[int(c[i:i + 2], 16) for i in (1, 3, 5)]
                         for c in chips], np.float32) / 255.0
    relaxed = chip_rgb[d2.argmin(-1)]
    out = (out.reshape(-1, 3) * (1 - pull[:, None]) + relaxed * pull[:, None]
           ).reshape(out.shape)
    # gentle micro-tone noise breaks colour-band steps (PPR tint-noise idea)
    rng = np.random.default_rng(h32("tone" + seed_key))
    tone = _wrap_gauss_np(rng.random(src.shape[:2]).astype(np.float32), 6.0)
    tone = (tone - tone.mean()) * 0.05
    out = np.clip(out + tone[..., None], 0, 1)
    return _seam_blend(out, band=10).astype(np.float32)


# --------------------------------------------------------------------------
# anchor stage (GPU)
# --------------------------------------------------------------------------
def load_ctx():
    from pprdif.models import load_model
    return load_model("sdxl-turbo", verbose=True)


def match_lum(src: np.ndarray, ref: Dict) -> np.ndarray:
    """Local luminance mapping, robust to shorter measured percentile lists."""
    from pprdif.channels import _lum
    cur = _lum(src)
    ref_p = np.array(ref["luminance_p"][:7], np.float32) / 255.0
    n = len(ref_p)
    anchors = np.array([5, 10, 25, 50, 75, 90, 95], np.float32)[:n]
    cur_p = np.percentile(cur, anchors).astype(np.float32)
    lut = np.interp(np.linspace(0, 1, 256), cur_p, ref_p).astype(np.float32)
    tgt = lut[np.clip((cur * 255).astype(np.int32), 0, 255)]
    return np.clip(src * (tgt / np.maximum(cur, 1e-3))[..., None], 0, 1
                   ).astype(np.float32)


def new_family_anchor(sampler, fam: str, info: Dict, seed: int) -> None:
    from pprlib.quality import load_spec
    from pprdif.prompting import NEGATIVE, colour_words, STYLE_SUFFIX

    src = load_rgb(os.path.join(HERE, "output_diff", "cache",
                                f"{info['src']}_master.png"))
    spec = load_spec()["materials"][fam]
    src = match_lum(src, spec)                             # paint ramp first
    words = ", ".join(colour_words(c) for c in info["palette"])
    prompt = (f"{info['subject']}, {words} palette, "
              f"saturated stylised surface detail, {STYLE_SUFFIX}")
    seeds = [0xD1FFED + h32(fam),
             int(0xD1FFED + h32(fam) * 2654435761 % (1 << 30)),
             int(0xD1FFED + h32(fam) * 40503 % (1 << 30))]
    print(f"[anchor] {fam}: img2img 512^2 (3 single-image calls)")
    imgs = np.stack([sampler.img2img([prompt], src, 512, [s], 3, 0.7,
                                     0.55, NEGATIVE)[0] for s in seeds])
    os.makedirs(ANCHORS, exist_ok=True)
    for k, im in enumerate(imgs[:-1]):
        Image.fromarray((im * 255).astype(np.uint8)).save(
            os.path.join(ANCHORS, f"{fam}_variant_{k}.png"))
    Image.fromarray((imgs[-1] * 255).astype(np.uint8)).save(
        os.path.join(ANCHORS, f"{fam}_master.png"))


def background_anchor(sampler, name: str, init: np.ndarray, seed: int) -> None:
    from pprdif.prompting import NEGATIVE, STYLE_SUFFIX
    h = h32(name)
    hue_words = ("deep violet-blue shadows, distant amber glow pockets"
                 if "frontier" in name else
                 "earthy amber shadows, warm deep browns"
                 if "hollows" in name else
                 "cool slate shadows with faint warm lamps")
    kind = ("rounded far-cavern rock silhouettes in misty depth layers"
            if "caverns" in name or "distant" in name else
            "backwall carved dark rock face with soft dents"
            if "backwall" in name else
            "half-hidden rocky formations jutting from the dark")
    prompt = (f"dark distant cavern background fill, {kind}, {hue_words}, "
              f"stylised game background, soft depth layers, {STYLE_SUFFIX}")
    seeds = [0x9ABC + (h & 0xFFFF), 0x9ABE + (h & 0xFFFF)]
    imgs = np.stack([sampler.img2img([prompt], init, 512, [s], 3, 0.7,
                                     0.40, NEGATIVE)[0] for s in seeds])
    os.makedirs(ANCHORS, exist_ok=True)
    k = h % len(imgs)
    Image.fromarray((imgs[k] * 255).astype(np.uint8)).save(
        os.path.join(ANCHORS, f"bg__{name}.png"))


def build_anchors(seed: int) -> None:
    need_fams = [f for f in NEW_FAMILIES if not os.path.exists(
        os.path.join(ANCHORS, f"{f}_master.png"))]
    # background names + init need no GPU until we get here
    bgs = sorted(
        os.path.splitext(f)[0]
        for f in os.listdir(os.path.join(DEFAULT, "textures"))
        if f.startswith("background") and f.endswith(".png")
        and "_normal" not in f)
    need_bgs = [b for b in bgs if not os.path.exists(
        os.path.join(ANCHORS, f"bg__{b}.png"))]
    if not need_fams and not need_bgs:
        print("[anchors] cache complete")
        return
    print(f"[anchors] generating {len(need_fams)} families "
          f"+ {len(need_bgs)} backgrounds (one model load)")
    sampler = _Sampler(load_ctx(), seamless=True)
    for fam in need_fams:
        new_family_anchor(sampler, fam, NEW_FAMILIES[fam], seed)
    for b in need_bgs:
        init = load_rgb(os.path.join(
            DEFAULT, "textures", f"{b}.png"))[..., :3]
        background_anchor(sampler, b, init, seed)
    del sampler


# Subjects for the per-material GPU augmentation prompt (canonical
# families; NEW_FAMILIES carry their own 'subject' entry).
SUBJECTS = {
    "sediment": "sandy desert sediment pebble bed",
    "clay": "warm clay lumps",
    "dark_rock": "dark basaltic rock bed",
    "metal_ore": "ore chunks embedded in rock",
    "crystal": "crystal shard cluster",
    "cavern": "swirling cave gas volume",
    "water": "glowing liquid volume",
}


# late binding so module stays torch-free at import
def _Sampler(*a, **kw):
    from pprdif.sampler import Sampler
    return Sampler(*a, **kw)


# --------------------------------------------------------------------------
# export stage
# --------------------------------------------------------------------------
def wrap_shrink(img_u8: np.ndarray, size: int) -> np.ndarray:
    """Downscale uint8 images with wrap safety: INTER_AREA at exact integer
    factors is a box mean, which preserves toroidal continuity (LANCZOS
    ringing amplifies residual seams at the borders)."""
    import cv2
    if img_u8.shape[0] % size == 0 and img_u8.shape[0] != size:
        return cv2.resize(img_u8, (size, size),
                          interpolation=cv2.INTER_AREA)
    return np.asarray(Image.fromarray(img_u8).resize(
        (size, size), Image.LANCZOS))


def flatten_albedo(img: np.ndarray, strength: float = 0.40,
                   sigma_low: float = 8.0) -> np.ndarray:
    """Remove baked illumination from the shipped albedo tile.

    Albedo is base colour only; lighting is reconstructed in realtime from
    normal / AO / roughness / etc. The diffusion anchors bake a broad
    illumination gradient plus per-pebble shading into luminance, which
    reads as high-frequency noise once minified. Homomorphic-high-pass the
    log luminance with a periodic blur to drop the low-frequency light
    field, then keep only `strength` of the remaining luminance detail
    around the tile median; chromaticity is preserved exactly. The full
    relief stays in the detailed source used for the normal/AO/height
    channels.
    """
    from pprdif.channels import _wrap_gauss_np
    a = np.clip(img, 0, 1).astype(np.float32)
    l = np.maximum(0.2126 * a[..., 0] + 0.7152 * a[..., 1]
                   + 0.0722 * a[..., 2], 1e-4)
    detail = np.log(l) - _wrap_gauss_np(np.log(l), sigma_low)
    target = np.clip(float(np.median(l)) * np.exp(strength * detail), 0, 1)
    return np.clip(a * (target / l)[..., None], 0, 1).astype(np.float32)


def normal_rgba(albedo: np.ndarray, size: int, default_textures: str = "",
                name: str = "", ref_strength: float = 3.0,
                h: Optional[np.ndarray] = None,
                calibrate: bool = True) -> np.ndarray:
    """Normal map + alpha=255; derived with the G5/G6-closing chain.

    Encoded in the default pack's convention: rgb = (n + 1) / 2, i.e. a flat
    surface is (128, 128, 255); the engine renormalizes every mip level.

    The height field is downsampled to the shipped tile size *before* the
    toroidal gradient. Deriving at the 512 source and shrinking the encoded
    vectors averaged them toward flat, so the old maps carried only ~1/4 of
    the intended slope (mean |n.xy| 0.10 vs 0.235 in the default pack).

    With `default_textures`/`name`, the strength is solved by bisection so
    the tile's mean |n.xy| matches the default pack's normal for the same
    material (azurite stays spiky, water stays calm) instead of one global
    constant — the v6 field carries more intended slope than the old one.

    When `h` is supplied (the shared shipped height), the v6 analytic field
    is re-calibrated against the default pack's depth anchor; an adopted
    shading-inversion solve already carries its calibrated slope, so it uses
    the v10 physical strength 4.0 scaled by resolution
    (4.0 * size / 128) and is not re-bisected.
    """
    import cv2
    from pprdif.channels import (height_from_albedo, normal_from_height,
                                 normal_depth_target, normal_strength,
                                 strength_for)
    if h is None:
        h = height_from_albedo(albedo)
        if h.shape[0] != size or h.shape[1] != size:
            h = cv2.resize(h.astype(np.float32), (size, size),
                           interpolation=cv2.INTER_AREA)
        if name and default_textures and os.path.isdir(default_textures):
            strength = strength_for(
                h, normal_depth_target(default_textures, name))
        else:
            strength = ref_strength
    else:
        h = np.asarray(h, np.float32)
        if h.shape[0] != size or h.shape[1] != size:
            h = cv2.resize(h, (size, size), interpolation=cv2.INTER_AREA)
        if calibrate and name and default_textures and os.path.isdir(
                default_textures):
            strength = strength_for(
                h, normal_depth_target(default_textures, name))
        else:
            # A supplied height already carries the solved slope scale.
            # Use the ONE shipped convention (see channels.normal_strength):
            # the solver and the adoption clamp measured this height with
            # the same strength, so encoding it with another would ship a
            # different relief than the one that was calibrated.
            strength = normal_strength(size)
    n = normal_from_height(h, strength)
    rgb = np.clip((n * 0.5 + 0.5) * 255.0, 0, 255).astype(np.uint8)
    a = np.full((size, size, 1), 255, np.uint8)
    return np.concatenate([rgb, a], -1)


def ao_data(albedo: np.ndarray, h: Optional[np.ndarray] = None
            ) -> np.ndarray:
    """HxW in [0,1]: white = unobstructed, dark = occluded (G6 chain)."""
    from pprdif.channels import ao_from_height, height_from_albedo
    if h is None:
        h = height_from_albedo(albedo)
    return np.clip(ao_from_height(h), 0, 1)


def cavity_data(albedo: np.ndarray, h: Optional[np.ndarray] = None
                ) -> np.ndarray:
    """HxW in [0,1]: bright = crevices/holes (cavity mask for GI decals).

    Coarse-minus-fine height band, same smoothing recipe as the pipeline's
    cavity-AO leg, aligned so bright pixels sit inside concave detail.
    """
    from pprdif.channels import (
        _wrap_gauss_np, height_from_albedo,
    )
    if h is None:
        h = height_from_albedo(albedo)
    hn = (h - h.min()) / max(h.max() - h.min(), 1e-6)
    # coarse-minus-fine is positive on CREVICES (a pit is below its own
    # wide blur); the inverse difference is positive on raised features,
    # which is what this channel used to ship
    cav = _wrap_gauss_np(hn, 7.0) - _wrap_gauss_np(hn, 2.0)
    cav = _wrap_gauss_np(cav, 2.6)
    return np.clip((cav - cav.min()) / max(cav.max() - cav.min(), 1e-6),
                   0, 1) ** 1.25


def emissive_data(albedo: np.ndarray, name: str, target_hex: str,
                  mineral_mask: Optional[np.ndarray] = None
                  ) -> np.ndarray:
    """Mineral-region ore glow; other materials use their luminance class."""
    from pprdif.channels import _wrap_gauss_np
    weight = EMISSIVE_CLASS.get(name, 0.0 if name not in GLOW_METALS else 0.35)
    if weight <= 0.0:
        return None
    from pprdif.channels import _lum
    lum = _lum(albedo)
    if name in GLOW_METALS:
        if mineral_mask is None:
            mineral_mask = _mineral_footprint(albedo, albedo)
        # Emission follows the mineral, including dark veins, rather than
        # selecting unrelated bright rock flecks by luminance percentile.
        return np.clip(albedo * mineral_mask[..., None] * 0.85, 0, 1)
    if name in GEM_SET:
        if mineral_mask is None:
            return None
        # the emission belongs to the crystal, not to the rock around it:
        # the painted facets already carry the gem's colour
        return np.clip(albedo * mineral_mask[..., None] * 0.85 *
                       (0.45 + 0.55 * weight), 0, 1)
    else:
        e = np.clip((lum - 0.52) / 0.48, 0, 1) ** 1.6
        e = _wrap_gauss_np(e, 1.4)
        e = np.clip(e * 1.6, 0, 1)
    tint = (hex_mean(target_hex) / 255.0 / max(
        hex_mean(target_hex).mean() / 255.0, 1e-3)) * weight
    return np.clip(albedo * e[..., None] * (0.55 + 0.45 * tint[None, None, :]),
                   0, 1)


def gray_rgba(g: np.ndarray, size: int) -> np.ndarray:
    from pprdif.channels import _seam_blend
    g3 = np.clip(g, 0, 1).astype(np.float32)[..., None]
    rr = (_seam_blend(g3, band=6)[..., 0] * 255).astype(np.uint8)
    rr = wrap_shrink(rr, size)
    rgb = np.stack([rr, rr, rr], -1)
    return np.concatenate([rgb, np.full((size, size, 1), 255, np.uint8)], -1)


SEGMENT_DESCRIPTORS = {
    "_ao": ("data", "ao: white unobstructed / dark occluded (AO support)"),
    "_cavity": ("data", "cavity: bright crevices"),
    "_emissive": ("color", "emissive glow support channel"),
}


def transmittance_data(albedo: np.ndarray, name: str,
                      mineral_mask: Optional[np.ndarray] = None
                      ) -> np.ndarray:
    """Subsurface / light-transmission mask (bright = transmits light).

    Family-targeted like the game sheet's Transmittance channel: glass- and
    crystal-class materials (gems, salts, liquids, gases) carry a real
    translucent field anchored on their luminance; opaque stones keep a
    low-level thin-edge field so authored borders can still fade later.

    The gems are the exception: their family is now `dark_rock` (their
    host is rock), so their translucency is keyed on the MATERIAL, and on
    the game's own `alpha_mode` — `azurite` and `sulfur` are declared
    opaque and must not become translucent. For a gem the transmission is
    the crystal's, not the rock's, so it follows the gem mask.
    """
    from pprdif.channels import _lum
    lum = _lum(albedo)
    l_n = (lum - lum.min()) / max(lum.max() - lum.min(), 1e-6)
    fam = FAMILY_OF[name]
    if name in GEM_SET:
        if game_alpha_mode(name) == "blend":
            # the crystal transmits, the rock does not: a 0.30 host shipped
            # a transparent rock bed (Astra 2026-11-13)
            base, k = 0.04, 0.62
        else:
            base, k = 0.045, 0.10
        if mineral_mask is not None:
            return np.clip(base + k * mineral_mask, 0, 1).astype(np.float32)
        return np.clip(base + k * l_n, 0, 1).astype(np.float32)
    if name in ("water", "brine", "polluted_water"):
        base, k = 0.52, 0.34
    elif fam in ("crystal", "halite"):
        base, k = 0.30, 0.36
    elif fam == "cavern":
        base, k = 0.18, 0.26
    elif name in ("crude_oil", "magma"):
        base, k = 0.10, 0.22
    elif name in ("slime", "algae", "snow", "ice", "polluted_ice",
                  "polluted_oxygen"):
        base, k = 0.20, 0.28
    else:
        base, k = 0.045, 0.10
    return np.clip(base + k * l_n, 0, 1).astype(np.float32)


def roughness_data(alb: np.ndarray, base: float,
                   name: Optional[str] = None,
                   h: Optional[np.ndarray] = None,
                   mineral_mask: Optional[np.ndarray] = None) -> np.ndarray:
    """Surface roughness with glossy mineral regions in a matte matrix."""
    from pprdif.channels import roughness_from_albedo
    if name in GLOW_METALS:
        if mineral_mask is None:
            mineral_mask = _mineral_footprint(alb, alb)
        # the vein gloss target is per-ore (ORE_VEIN); the 0.22 fallback
        # keeps a glow metal without a registry entry describable
        gloss = ORE_VEIN.get(name, {}).get("gloss", 0.22)
        return (0.95 * (1.0 - mineral_mask)
                + gloss * mineral_mask).astype(np.float32)
    if name in GEM_SET and mineral_mask is not None:
        # the crystal facets take the game's own declared roughness for the
        # material, clamped so even the dullest gem still reads as polished
        # against the matte rock; the rock around them stays matte
        gloss = float(np.clip(base, 0.02, 0.55))
        return (0.95 * (1.0 - mineral_mask)
                + gloss * mineral_mask).astype(np.float32)
    return roughness_from_albedo(alb, float(np.clip(base, 0.02, 1.0)),
                                 name=name, h=h)


def wetness_data(alb: np.ndarray, name: str,
                 h: Optional[np.ndarray] = None) -> np.ndarray:
    """Wet film pooled in cavities + low-frequency damp patches."""
    from pprdif.channels import (
        ao_from_height, height_from_albedo, wetness_field,
    )
    if h is None:
        h = height_from_albedo(alb)
    ao = ao_from_height(h)
    w = wetness_field(h, ao, h.shape[0], h32(name))
    # wetness is a film on rock. Ore/metal surfaces are dry, cavern volumes
    # are not a wet film, and the industrial crystal is sealed; the field
    # stays an artistic support map but its scale is per class now.
    factor = {"metal_ore": 0.15, "crystal": 0.25, "cavern": 0.0}.get(
        FAMILY_OF.get(name, ""), 1.0)
    return np.clip(w * factor, 0.0, 0.95).astype(np.float32)


def fog_data(name: str, size: int = TEX_SIZE) -> np.ndarray:
    """Volumetric fog density gate: gases/liquids hazy, rocks lean."""
    from pprdif.channels import fog_field
    f = fog_field(size, h32(name))
    fam = FAMILY_OF[name]
    if fam in ("cavern", "water"):
        return np.clip(f * 1.18 + 0.10, 0, 1).astype(np.float32)
    if name in ("magma", "crude_oil", "slime", "algae"):
        return np.clip(f * 1.02, 0, 1).astype(np.float32)
    return np.clip(f * 0.66, 0, 1).astype(np.float32)


def height_data(alb: np.ndarray, h: Optional[np.ndarray] = None
                ) -> np.ndarray:
    """Height field in [0,1] linear (the G5/G6-closing chain)."""
    from pprdif.channels import height_from_albedo
    if h is None:
        h = height_from_albedo(alb)
    return ((h - h.min()) / max(h.max() - h.min(), 1e-6)
            ).astype(np.float32)


# One deterministic identity colour per material.  Sorted order makes the
# assignment stable across runs/exports; every one of the 63 materials gets a
# distinct hue, unlike the old globally-seeded watershed palette that reused
# colours between tiles. NOTE: adding or renaming a material shifts the hue
# assigned to later entries; the ids are stable for a FIXED registry.
_MATERIAL_ORDER = sorted(FAMILY_OF)
_MATERIAL_ID_RGB: Dict[str, Tuple[int, int, int]] = {}
for _i, _n in enumerate(_MATERIAL_ORDER):
    _r, _g, _b = colorsys.hsv_to_rgb(
        _i / max(len(_MATERIAL_ORDER), 1), 232 / 255.0, 238 / 255.0)
    _MATERIAL_ID_RGB[_n] = (int(round(_r * 255)),
                            int(round(_g * 255)),
                            int(round(_b * 255)))


def material_id_data(alb: np.ndarray, h: Optional[np.ndarray] = None,
                     name: Optional[str] = None) -> np.ndarray:
    """Per-material identity colour.

    Each material gets one unique, stable RGB label over the whole tile so a
    consumer can identify the material by colour.  The label is independent
    of the watershed/topology noise the old channel encoded (which reused
    hues and made different materials indistinguishable).
    """
    rgb = _MATERIAL_ID_RGB.get(name or "", (128, 128, 128))
    out = np.empty((alb.shape[0], alb.shape[1], 3), np.float32)
    out[...] = np.array(rgb, np.float32) / 255.0
    return out


def opacity_data(alb_small: np.ndarray) -> np.ndarray:
    """Authored tile border in the marching-squares top-edge language.

    The border is the iso-line of a smoothed pebble-cluster field: clusters
    push the cut outward to the tile edge, inter-cluster gaps recede up to
    ~`band` pixels, and the transition is a ~1 px anti-aliased contour.
    Interior is fully opaque. The previous 14%-of-tile smoothstep read as a
    soft gradient (the whole fade band was semi-transparent); this is a hard
    chunky cut like ref_crops/s{1,3}_ms_top_edge.png. Returns HxW alpha.
    """
    from pprdif.channels import _lum, _wrap_gauss_np
    s = alb_small.shape[0]
    l = _lum(alb_small)
    peb = _wrap_gauss_np(np.clip(l, 0, 1), 2.2)
    p_n = (peb - peb.min()) / max(peb.max() - peb.min(), 1e-6)
    # smoothed cluster field -> chunky contour (not a per-pixel threshold).
    # Lower threshold + wider band than the first hard-cut pass so isolated
    # clusters scallop the silhouette ~9% into the tile, as in the refs.
    c = np.clip((_wrap_gauss_np(p_n, 2.5) - 0.38) / 0.34, 0, 1)
    c = c * c * (3 - 2 * c)
    yy, xx = np.mgrid[0:s, 0:s].astype(np.float32)
    d = np.minimum(np.minimum(yy, xx), np.minimum(s - 1 - yy, s - 1 - xx))
    band = max(4.0, s * 0.09)
    feather = 1.1
    offset = band * (1.0 - c) - feather * c
    t = np.clip((d - offset) / feather, 0, 1)
    a = t * t * (3 - 2 * t)
    return np.clip(_wrap_gauss_np(a, 0.4), 0, 1).astype(np.float32)


# wear intensity per family: stones weather hard, crystal/gas/liquid lean
WEAR_LEVEL = {
    "sediment": 1.00, "clay": 0.95, "dark_rock": 1.05, "refined_carbon": 0.85,
    "metal_ore": 1.10, "rusted_ore": 1.25, "crystal": 0.45, "halite": 0.35,
    "cavern": 0.25, "water": 0.35, "muck": 0.28,
}


def _stamp_segment(plate: np.ndarray, p0: np.ndarray, dvec: np.ndarray,
                   width: float, depth: float, S: int) -> None:
    """Wrap-safe gaussian stamp of one scratch segment onto the plate."""
    yy, xx = np.mgrid[0:S, 0:S].astype(np.float32)
    ddx, ddy = dvec
    ex = ((xx - p0[0] + S / 2) % S) - S / 2
    ey = ((yy - p0[1] + S / 2) % S) - S / 2
    dd = ddx * ddx + ddy * ddy
    t = np.clip((ex * ddx + ey * ddy) / max(dd, 1e-6), 0, 1)
    px = ((p0[0] + t * ddx - xx + S / 2) % S) - S / 2
    py = ((p0[1] + t * ddy - yy + S / 2) % S) - S / 2
    d = np.sqrt(px * px + py * py)
    plate -= depth * np.exp(-np.square(d / width)).astype(np.float32)


def synth_wear(name: str, size: int = 512) -> np.ndarray:
    """Fallback wear plate (no GPU): wrap-safe crack polylines, pits, dust."""
    from pprdif.channels import _wrap_gauss_np
    rng = np.random.default_rng(h32("wear" + name))
    S = size
    plate = np.full((S, S), 0.5, np.float32)
    for _ in range(int(rng.integers(18, 30))):
        n_seg = int(rng.integers(4, 12))
        p0 = np.array([rng.uniform(0, S), rng.uniform(0, S)], np.float32)
        ang = float(rng.uniform(0, np.pi))
        seg_len = float(rng.uniform(40, 130))
        for _ in range(n_seg):
            ang += float(rng.uniform(-0.6, 0.6))
            dvec = np.array([np.cos(ang), np.sin(ang)],
                            np.float32) * seg_len
            _stamp_segment(plate, p0, dvec, 1.6, 0.22, S)
            p0 = (p0 + dvec) % S
    plate = -0.30 * _wrap_gauss_np(
        (rng.random((S, S)) > 0.996).astype(np.float32), 1.0) + plate
    dust = _wrap_gauss_np(rng.random((S, S)).astype(np.float32), 28.0)
    return np.clip(plate - 0.06 + 0.28 * dust, 0, 1)[..., None].repeat(3, -1)


def wear_field(plate: np.ndarray) -> Dict[str, np.ndarray]:
    """Extract scratch / pit / dust fields in [0,1] from a wear plate."""
    import cv2
    from pprdif.channels import _wrap_gauss_np, _lum
    lw = _lum(plate)
    fine = lw - _wrap_gauss_np(lw, 2.4)
    gx = np.abs(lw - np.roll(lw, 1, 1))
    gy = np.abs(lw - np.roll(lw, 1, 0))
    grain = _wrap_gauss_np(np.sqrt(gx * gx + gy * gy), 0.9)
    e = fine * (0.6 + 1.6 * grain)
    e = _wrap_gauss_np(e, 0.85)
    e = (e - np.percentile(e, 55)) / max(
        np.percentile(e, 99) - np.percentile(e, 55), 1e-6)
    pit = np.clip(_wrap_gauss_np(fine * 2.2, 1.5), 0, 1) ** 2.0
    dust = _wrap_gauss_np(np.clip(lw - float(np.percentile(lw, 35)), 0, 1),
                          16.0)
    dust = np.clip(dust / max(dust.max(), 1e-6), 0, 1)
    return {"scratch": np.clip(e, 0, 1), "pit": pit, "dust": dust}


def wear_layers(alb: np.ndarray, name: str) -> np.ndarray:
    """Deterministic procedural wear & tear at source scale: dark hairline
    scratches, pitted micro holes, dusty patina deposits + edge chips,
    drawn from a synthetic per-material plate (all wrap-safe). These
    procedural layers run BEFORE the GPU augmentation stage, whose job is
    to naturalize their synthetic look with real detail."""
    from pprdif.channels import _wrap_gauss_np
    fam = FAMILY_OF[name]
    level = WEAR_LEVEL.get(fam, 0.9)
    f = wear_field(synth_wear(name, alb.shape[0]))
    rng = np.random.default_rng(h32(name) ^ 0xC0FFEE)
    s_level = level * float(rng.uniform(0.75, 1.25))
    a = np.clip(alb, 0, 1).astype(np.float32)
    lum = a @ np.array([0.35, 0.5, 0.15], np.float32)
    w_scr = np.clip(0.30 + 0.70 * (1.0 - np.abs(lum - 0.35)), 0, 1)
    a *= (1.0 - 0.30 * s_level * f["scratch"] * w_scr)[..., None]
    a *= (1.0 - 0.26 * s_level * f["pit"])[..., None]
    dust = f["dust"] * s_level * 0.26
    tint_mean = a.reshape(-1, 3).mean(0)
    a = a + dust[..., None] * (np.maximum(tint_mean, 0.30) - a) * 0.5
    hh = _wrap_gauss_np(lum - _wrap_gauss_np(lum, 6.0), 1.6)
    chips = np.clip(hh - float(np.percentile(hh, 90)), 0, 1)
    chips = np.clip(chips / max(chips.max(), 1e-6), 0, 1) * s_level
    a = np.clip(a + chips[..., None] * 0.14, 0, 1)
    return np.clip(a, 0, 1).astype(np.float32)


AUG_VERSION = 3

# Bumped whenever ANY material's pre-augment tile changes. The augment
# cache stores an img2img result OF the tile, so a stale key would
# silently reuse diffusion detail generated over the previous bed.
# v14: the chip-snap fix changed the pre-augment tile of 50 of 58
# retint-path materials, and the ore rework changed the retint target
# (hence the key) of the five vein materials.
# v15: the gem rework moved the eight gems to the dark_rock family, the
# shatter technique and a gem-tinted host, so their pre-augment tiles
# changed too.
# v15b: the crystals are now painted BEFORE the augment, so the gems'
# pre-augment tile changed again.
# v15c: the contact shadow, the rim blend and the per-crystal coverage
# measurement changed it once more.
# v15d: the boundary apron moved POST-augment (gem_embed_apron), on the
# augmented tile's own pixels. Every pre-augment merge feature tested —
# feathered alpha, tint halo, rim splinters, rock chips biting the rim —
# was blended away by the model as a colour stain; the pre-augment tile
# is back to the clean crystals that the model renders legibly.
HOST_REVISION = 12

# Per-family detail language for the augmentation prompt. Gases/liquids and
# crystals must not be told to grow rock cracks — that was bleeding stone
# damage into every family. Stones keep the worn/weathered vocabulary.
AUG_DETAIL = {
    "sediment": "grainy sand detail, chipped pebble edges, settled dust",
    "clay": "crazed mud cracks, soft clod relief, powdery dust",
    "dark_rock": "angular fracture facets, mineral speckle, dusty crevices",
    "metal_ore": "ore vein glints, oxidized crust, mineral speckle",
    "rusted_ore": "flaking oxide crust, pitted corrosion, powdery rust",
    "crystal": "faceted glints, internal fracture lines, frosty micro-detail",
    "halite": "translucent cube facets, bright edge glints, frosty micro-detail",
    "cavern": "wispy volumetric billows, fine mist striations, soft turbulence",
    "water": "caustic filaments, foam cell detail, fine ripples",
    "muck": "soft clustered moss beads, wet organic sheen, fine fuzzy "
            "detail",
    "refined_carbon": "fine carbon grain, sharp facet highlights, dusty edges",
}

# compact style tail: subject + palette + detail must all survive CLIP's
# 77-token window, so the long generic suffix is not used here
AUG_STYLE = "chunky stylized game texture, toplight, matte, no grid, no seams"
_NOGPU_WARNED = False


def _augment_score(post: np.ndarray, alb: np.ndarray) -> float:
    """Candidate quality: detail gain MINUS grain and hue-drift penalties.

    A pure high-pass ratio rewards more texture of any kind: grain, damaged
    silhouettes and family cross-talk all score as "detail". The penalties
    are deliberately gentle — they only break ties between candidates, they
    do not reject a material's whole augment.
    """
    from pprdif.channels import _lum, _wrap_gauss_np

    def detail(x: np.ndarray) -> float:
        l = _lum(x)
        return float(np.abs(l - _wrap_gauss_np(l, 0.8)).mean())

    gain = detail(post) / max(detail(alb), 1e-6)
    ah, _, _ = hsv(np.clip(alb, 0, 1))
    oh, _, _ = hsv(np.clip(post, 0, 1))
    drift = float(np.abs(((oh - ah + np.pi) % (2 * np.pi)) - np.pi).mean())
    # >2.2x the authored high-pass energy is grain, not structure: past the
    # knee the penalty is steeper than the gain, so a pathological candidate
    # loses to a clean one (real candidates sit at 1.1-1.6x)
    penalty = 1.6 * max(0.0, gain - 2.2) + 1.5 * max(0.0, drift - 0.12)
    return gain - penalty


def _augment_post(out: np.ndarray, alb: np.ndarray) -> np.ndarray:
    """Deterministic contract for every GPU augment — applied identically on
    cache miss and cache hit (the old hit path skipped the luminance restore,
    so --no-gpu output differed from the GPU run).

    1. luminance percentile restore onto the pre-aug tile (structure stays
       augmented, brightness/contrast stay authored);
    2. hue/saturation restore toward the authored tile, allowing only a
       small amount of diffusion colour drift — this is what stops the
       purple/green cross-talk between neighbouring material families;
    3. detail preservation (half the authored mid/high-frequency band) so
       the diffusion pass naturalizes the grain without flattening it;
    4. seam blend.
    """
    from pprdif.channels import _lum, _seam_blend
    out = np.clip(out, 0, 1).astype(np.float32)
    pcta = np.array([5, 10, 25, 50, 75, 90, 95], np.float32)
    cur, ref = _lum(out), _lum(alb)
    lut = np.interp(np.linspace(0, 1, 256),
                    np.percentile(cur, pcta), np.percentile(ref, pcta))
    g = lut[np.clip((cur * 255).astype(np.int32), 0, 255)]
    out = np.clip(out * (g / np.maximum(cur, 1e-3))[..., None], 0, 1)
    ah, asat, _ = hsv(alb)
    oh, osat, ov = hsv(out)
    dh = ((oh - ah + np.pi) % (2 * np.pi)) - np.pi
    h_new = (ah + np.clip(dh * 0.18, -0.18, 0.18)) % (2 * np.pi)
    s_new = np.clip(asat * 0.86 + osat * 0.14, 0, 1)
    s_new = np.where(asat < 0.05, np.minimum(s_new, 0.05), s_new)
    out = hsv_merge(h_new, s_new, ov)
    # 3. detail preservation: keep half of the authored mid/high-frequency
    # relief (sigma 4 at source scale survives the 512 -> 256 downscale).
    # Low-strength img2img tends to flatten this grain; without the restore
    # the "augmented" tile measures less detailed than the procedural one.
    from pprdif.channels import _wrap_gauss_np
    l_out = _lum(out)
    fine = _lum(alb) - _wrap_gauss_np(_lum(alb), 4.0)
    l_new = np.clip(l_out + 0.5 * fine, 1e-3, 1.0)
    out = np.clip(out * (l_new / np.maximum(l_out, 1e-3))[..., None], 0, 1)
    return _seam_blend(out, band=10).astype(np.float32)


def gpu_augment(sampler, alb: np.ndarray, name: str, rgbhex: str,
                candidates: int = 2) -> Tuple[np.ndarray, str]:
    """GPU stylization stage.

    Runs after the host shaping/wear and — deliberately — after the gem
    crystals are painted, so the model adds its detail over them; the ore
    veins and the gem boundary apron are applied after this stage because
    the model destroys them. The authored luminance/chroma contract is
    restored by `_augment_post`. `candidates` seeds are tried and scored by
    `_augment_score` (micro-detail gain with grain and hue-drift penalties).

    The cache key is an IDENTITY key (name + authored colour + augment
    version + HOST_REVISION), not a content hash: it is stable across
    cv2 float/SIMD differences, but a changed anchor, prompt or model does
    NOT invalidate it automatically. One single-image call at a time (VRAM
    discipline)."""
    import hashlib
    from pprdif.prompting import NEGATIVE, colour_words
    tag = f"v{AUG_VERSION}c{int(candidates)}"
    # stable identity key (name + authored colour + pipeline version + host
    # revision) rather than raw pixel bytes: tiny cv2 float/SIMD differences
    # between processes were flipping 1-2 materials into a cache miss on
    # every --no-gpu rerun.
    key = hashlib.md5(
        f"{name}|{rgbhex}|{tag}|{HOST_REVISION}".encode()).hexdigest()[:16]
    path = os.path.join(ANCHORS, f"aug__{name}__{key}.png")
    if os.path.exists(path):
        return _augment_post(load_rgb(path), alb), "cache-hit"
    if sampler is None:
        global _NOGPU_WARNED
        if not _NOGPU_WARNED:
            print("[augment] --no-gpu with a cold cache: shipping "
                  "procedural-only tiles, not the GPU pack")
            _NOGPU_WARNED = True
        return alb.astype(np.float32), "procedural-only"
    fam = FAMILY_OF[name]
    subject = NEW_FAMILIES[fam]["subject"] if fam in NEW_FAMILIES else \
        SUBJECTS[fam]
    detail = AUG_DETAIL.get(fam, AUG_DETAIL["sediment"])
    if name in GEM_SET:
        # the diffusion must see the CRYSTALS it is adding detail to: the
        # prompt names the gem's own saturated colour, not the dark host
        # tint, or the model pulls the crystals toward the rock
        subject = ("dark rock bed with bright faceted crystal clusters "
                   "embedded in it")
        detail = ("angular fracture facets, mineral speckle, dusty crevices, "
                  "crystal cleavage planes")
        words = ", ".join(colour_words(GEM_SPEC[name]["palette"][1]))
    else:
        words = ", ".join(colour_words(rgbhex))
    prompt = (f"{subject}, {words} palette, {detail}, {AUG_STYLE}")
    src = (np.clip(alb, 0, 1) * 255).astype(np.uint8)
    best, best_score = None, -np.inf
    for k in range(max(1, int(candidates))):
        seed = 0xADEC0DE + h32(name) + k * 0x9E37
        raw = sampler.img2img([prompt], src.astype(np.float32) / 255.0, 512,
                              [seed], 3, 0.7, 0.38, NEGATIVE)[0]
        score = _augment_score(_augment_post(raw, alb), alb)
        if best is None or score > best_score:
            best, best_score = raw, score
    os.makedirs(ANCHORS, exist_ok=True)
    Image.fromarray((np.clip(best, 0, 1) * 255).astype(np.uint8)).save(path)
    return _augment_post(best, alb), "diffusion-aug"


# --------------------------------------------------------------------------
# cavity-vein ore model — the mineral is deposited in the host's cavities
# --------------------------------------------------------------------------
# STAIN  : the host rock tone.  The host is a STAINED rock: it carries the
#          ore's hue at low chroma, so the tile's mean reads as that ore at
#          gameplay distance (a neutral grey host collapses every ore to the
#          same grey — measured dE 5.8 between copper and uranium).
# VEIN   : the saturated mineral tone deposited in the rock's cavities, plus
#          a secondary mineral phase (oxidation / alteration product).
# gloss  : the vein's roughness target.
#
# The three colours are deliberately separated: copper is warm orange, iron
# is deep blood red, uranium is green, autunite is yellow-green. Applied
# AFTER the GPU augment (so the augment never sees the vein relief) and
# BEFORE the downscale/flatten; the vein relief therefore also drives the
# derived normal/height/AO maps, and the vein is the most chromatic region,
# so the existing `_mineral_footprint` machinery lights exactly the vein
# network. The retint target is the stain, not the game swatch, so the five
# vein materials' augment cache keys change and they legitimately re-run on
# the GPU.
ORE_VEIN: Dict[str, dict] = {
    "wolframite": dict(stain="#6E7A94",
                       vein=("#A8B4CE", "#D2DCEC", "#3E4A66"),
                       alt="#8A7050", gloss=0.24),
    "copper_ore": dict(stain="#A9713C",
                       vein=("#D98A44", "#F0B87C", "#8A4A22"),
                       alt="#3FB08E", gloss=0.30),
    "iron_ore": dict(stain="#8E3524",
                     vein=("#BC3A22", "#DC6A42", "#5E1408"),
                     alt="#7E5A44", gloss=0.24),
    "uranium_ore": dict(stain="#3E9A52",
                        vein=("#3ED268", "#7CE89C", "#0E6B2C"),
                        alt="#C8D840", gloss=0.34),
    "autunite": dict(stain="#9AAA38",
                     vein=("#D6E84E", "#F0F8A0", "#7C8818"),
                     alt="#DFFF4F", gloss=0.28),
}

# --------------------------------------------------------------------------
# gem model: faceted crystal solids embedded in the host rock (v15)
# --------------------------------------------------------------------------
# A gem is a mineral in rock, like the v14 vein ores, but a SOLID rather
# than a deposit: each crystal is an irregular polygon base with a pyramid
# roof, rasterised with exact barycentric height and a true 3D face
# normal. The host is the gem's own hue at low chroma on a dark rock, so
# the tile reads as rock carrying that mineral instead of a carpet of
# shards.
#
# host   : the retint target — the gem's hue at saturation 0.18, lightness
#          0.34, derived from the game's declared colour. A neutral host
#          would collapse every gem toward the same grey at gameplay
#          distance.
# palette: dark / mid / bright, all SATURATED. A near-white entry bleaches
#          the tile into confetti, so the third entry is bright but
#          coloured.
# alt    : the second mineral phase, applied to ~20% of the crystals.
GEM_SPEC: Dict[str, dict] = {
    "crystal": dict(host="#554766",
                    palette=("#5B2E9E", "#8F4FE8", "#B583FF"), alt="#B48CFF"),
    "diamond": dict(host="#475866",
                    palette=("#5E7E92", "#9CC4DC", "#C4E2F2"), alt="#C8E4F4"),
    "emerald": dict(host="#476659",
                    palette=("#155F3B", "#25C86A", "#4BFF96"), alt="#4FE0A6"),
    "ruby": dict(host="#66474E",
                 palette=("#8E0E28", "#E82048", "#FF4A70"), alt="#E85070"),
    "azurite": dict(host="#475466",
                    palette=("#17408C", "#3070DC", "#5C9CFF"), alt="#5C93E8"),
    "fluorite": dict(host="#4E4766",
                     palette=("#5B3A9E", "#8F5FE0", "#B58AFF"), alt="#B48CFF"),
    "clear_quartz": dict(host="#474E66",
                         palette=("#6B7488", "#A0AEC4", "#CBD5E4"),
                         alt="#C9D2E2"),
    "sulfur": dict(host="#666047",
                   palette=("#8A6A12", "#E0C03C", "#F7DC6A"), alt="#F0D060"),
}

# the gem material set: the eight materials the crystal model owns
GEM_SET = set(GEM_SPEC)

# three size classes, mixed: the hero class carries the volume, the fine
# class the sparkle. A single size either leaves the facets unreadable (too
# small) or leaves the tile sparse (too large). The radii are at the 512
# source; the hero class is 30-58 px across at the shipped 256, which is
# what it takes for a facet to resolve against the host rock's own cells.
# (label, weight, radius_lo, radius_hi, roof_lo, roof_hi) at the 512 source
GEM_SIZE_CLASSES = (
    ("hero",   0.16, 30.0, 58.0, 20.0, 42.0),
    ("medium", 0.34, 16.0, 30.0, 11.0, 21.0),
    ("fine",   0.50,  8.0, 16.0,  5.0, 11.0),
)
# the coverage band the placement loop holds (measured on the 256
# equivalent, because 20-35% is a property of the shipped tile)
GEM_COVERAGE_TARGET = 0.22
GEM_COVERAGE_MAX = 0.40
GEM_CLUSTER_PER = (2, 4)              # crystals per cluster
GEM_TONE_WEIGHTS = (0.30, 0.50, 0.20)  # dark / mid / bright
GEM_ALT_FRACTION = 0.20               # crystals using the second phase
# roof amplitude per shipped pixel, scaled by the height field's own std,
# so the relief is scale-invariant to the solved field. Tuned by
# measurement: the crystal interior's mean |n.xy| must reach 1.6x the host
# rock's, with under 5% of the interior saturated.
GEM_ROOF_SCALE = 0.85
# world units the crystal's apex must clear the surrounding rock face
GEM_CLEARANCE = 0.30

# shared tuning knobs for the vein deposit (one place to re-tune the model)
VEIN_PARAMS = dict(threshold=0.45, width=2.5, cover=0.78, strength=0.92,
                   alt_fraction=0.28)


def cavity_field(alb: np.ndarray) -> np.ndarray:
    """The host rock's cavity network: the dips between chunk faces."""
    from pprdif.channels import _wrap_gauss_np, height_from_albedo
    h = height_from_albedo(alb)
    h = (h - h.min()) / max(float(h.max() - h.min()), 1e-6)
    return np.clip(_wrap_gauss_np(h, 6.0) - h, 0, 1)


def ore_veins(alb: np.ndarray, name: str, spec: dict,
              params: Optional[dict] = None, return_mask: bool = False):
    """Ore mineral deposited in the host rock's cavity network.

    The vein mask is the rock's own crevice field, widened into a mineral
    body and gated to a coherent lode subset, so veins run in connected
    regions instead of a uniform mesh. Deterministic via `h32("fn"+name)`
    and wrap-safe (only rolls and wrapped blurs).
    """
    from pprdif.channels import _wrap_gauss_np
    p = dict(VEIN_PARAMS)
    if params:
        p.update(params)
    S = alb.shape[0]
    rng = np.random.default_rng(h32("fn" + name))

    # the vein mask: the rock's own crevices, widened into a mineral body
    m = np.clip(cavity_field(alb) / p["threshold"], 0, 1)
    m = np.clip(_wrap_gauss_np(m, p["width"]) * 1.6, 0, 1)

    # only a coherent lode subset carries ore, so veins run in connected
    # regions instead of a uniform mesh
    zone = _wrap_gauss_np(rng.random((S, S)).astype(np.float32), S * 0.13)
    zone = (zone - zone.min()) / max(float(zone.max() - zone.min()), 1e-6)
    m = np.clip(m * np.clip((zone - (1.0 - p["cover"])) / 0.20, 0, 1), 0, 1)
    m = m * m * (3 - 2 * m)

    primary = np.array([[int(h[i:i + 2], 16) for i in (1, 3, 5)]
                        for h in spec["vein"]], np.float32) / 255.0
    alt_col = np.array([int(spec["alt"][i:i + 2], 16) for i in (1, 3, 5)],
                       np.float32) / 255.0
    which = _wrap_gauss_np(rng.random((S, S)).astype(np.float32), S * 0.09)
    which = (which - which.min()) / max(float(which.max() - which.min()), 1e-6)
    use_alt = np.clip((which - (1.0 - p["alt_fraction"])) / 0.12, 0, 1)[..., None]

    tone = _wrap_gauss_np(rng.random((S, S)).astype(np.float32), S * 0.045)
    tone = (tone - tone.min()) / max(float(tone.max() - tone.min()), 1e-6)
    idx = np.clip((tone * len(primary)).astype(int), 0, len(primary) - 1)
    col = primary[idx] * (1 - use_alt) + alt_col * use_alt

    # a thin metallic lip where the vein meets the rock face
    edge = np.clip(m - _wrap_gauss_np(m, 1.3), 0, 1)
    col = np.clip(col + edge[..., None] * 0.18, 0, 1)

    k = (m * p["strength"])[..., None]
    out = alb * (1 - k) + col * k
    # dark contact seam at the vein boundary
    seam = np.clip((np.abs(m - np.roll(m, 1, 1)) +
                    np.abs(m - np.roll(m, 1, 0))) * 1.6, 0, 1)
    out = np.clip(out * (1 - 0.26 * seam[..., None]), 0, 1)
    res = np.clip(_wrap_gauss_np(out, 0.45) * 0.3 + out * 0.7, 0, 1
                  ).astype(np.float32)
    if return_mask:
        # the vein's OWN footprint: the channel writers key on the deposit
        # that was painted, not on a saturation threshold that can pick up
        # unrelated bright rock
        return res, m.astype(np.float32)
    return res


# the light direction the facet shading is painted against. Any fixed
# direction works — the height field carries the real volume — but it must
# be constant so the pack is deterministic.
GEM_LIGHT = np.array([0.42, 0.58, 0.70], np.float32)
GEM_LIGHT /= float(np.linalg.norm(GEM_LIGHT))

# --------------------------------------------------------------------------
# gem solids: faceted crystals embedded in the host rock (v15)
# --------------------------------------------------------------------------
# A gem is a mineral in rock, like the v14 vein ores, but a SOLID rather
# than a deposit: each crystal is an irregular polygon base with a pyramid
# roof, rasterised with exact barycentric height and a true 3D face
# normal. The host is the gem's own hue at low chroma on a dark rock, so
# the tile reads as rock carrying that mineral instead of a carpet of
# shards.
#
# The crystals are painted into the tile BEFORE the GPU augment, so the
# diffusion model adds its detail over them too: the crystals then carry
# the same micro-detail as the rock they sit in, instead of reading as
# clean procedural polygons pasted onto an authored surface.
#
# Every crystal is rasterised in a LOCAL frame and scattered into the tile
# through wrapped indices, so a crystal that straddles the tile edge
# continues across it. Clamping the bounding box to the tile instead cuts
# such a crystal in half, which is what stopped the gems tiling.

# --------------------------------------------------------------------------
# geometry
# --------------------------------------------------------------------------
def _gem_dilate(mask: np.ndarray, radius: float) -> np.ndarray:
    """A wrap-safe maximum filter (the crystal's boundary feather).

    OpenCV 5 rejects BORDER_WRAP for the morphology filters, so the
    dilation is built from toroidal rolls instead.
    """
    r = int(max(1, round(radius)))
    out = mask.astype(np.float32).copy()
    for dy in range(-r, r + 1):
        for dx in range(-r, r + 1):
            out = np.maximum(out, np.roll(np.roll(mask, dy, 0), dx, 1))
    return out


def _gem_bary(px, py, angs, radii, s):
    """Barycentric coordinates of the apex inside one roof triangle."""
    s2 = (s + 1) % len(angs)
    B = np.array([radii[s] * np.cos(angs[s]),
                  radii[s] * np.sin(angs[s])], np.float32)
    C = np.array([radii[s2] * np.cos(angs[s2]),
                  radii[s2] * np.sin(angs[s2])], np.float32)
    area = float(B[0] * C[1] - B[1] * C[0])
    if abs(area) < 1e-6:
        z = np.zeros(px.shape, np.float32)
        return z, z, z
    bA = ((C[0] - B[0]) * (py - B[1]) - (C[1] - B[1]) * (px - B[0])) / area
    bB = ((-C[0]) * (py - C[1]) - (-C[1]) * (px - C[0])) / area
    bC = (B[0] * py - B[1] * px) / area
    return bA, bB, bC


def _gem_local(cry, size, scale):
    """The crystal's local frame and the wrapped tile indices it maps to.

    The crystal is rasterised in a LOCAL frame (offsets from its centre)
    and scattered into the tile through wrapped indices. Clamping the
    bounding box to the tile instead draws a crystal that straddles the
    edge on one side only — a crystal cut in half, which is exactly what
    stopped the gems tiling.
    """
    r = float(cry["radii"].max()) * scale * 1.15 + 3.0
    n = int(np.ceil(r)) + 2
    d = np.arange(-n, n + 1, dtype=np.float32)
    cx = int(round(cry["cx"] * scale))
    cy = int(round(cry["cy"] * scale))
    xs_abs = (cx + np.arange(-n, n + 1)) % size
    ys_abs = (cy + np.arange(-n, n + 1)) % size
    gx, gy = np.meshgrid(d, d)
    return gx, gy, xs_abs, ys_abs


def _gem_roof_mask(cry, gx, gy, scale):
    """The crystal's footprint and its roof height (normalised, 0..1).

    The outline is CHIPPED: the polygon's radius is modulated by a smooth
    noise in the crystal's local frame, so the silhouette is a broken,
    natural edge rather than a clean polygon. A clean polygon reads as a
    low-poly 3D model, not as a crystal.
    """
    px = gx - cry["apex"][0] * scale
    py = gy - cry["apex"][1] * scale
    angs = cry["angs"]
    radii = cry["radii"] * scale
    th = (np.arctan2(py, px) + 2 * np.pi) % (2 * np.pi)
    sec = np.clip(np.searchsorted(angs, th, side="right") - 1, 0,
                  len(angs) - 1)
    sec2 = (sec + 1) % len(angs)
    # the polygon's radius at this angle (linear between the vertices)
    span = (angs[sec2] - angs[sec]) % (2 * np.pi)
    t = ((th - angs[sec]) % (2 * np.pi)) / np.maximum(span, 1e-6)
    poly_r = radii[sec] + t * (radii[sec2] - radii[sec])
    # The outline is NOT chipped here on purpose: a ragged procedural
    # silhouette reads as ROCK to the diffusion model, which then blends the
    # crystal away. A clean polygon reads as a crystal, and the augment
    # breaks its edges organically.
    inside = np.zeros(px.shape, bool)
    roof = np.zeros(px.shape, np.float32)
    table = max(float(cry["table"]), 1e-3)
    for s in range(len(angs)):
        bA, bB, bC = _gem_bary(px, py, angs, radii, s)
        sel = (bA >= 0) & (bB >= 0) & (bC >= 0) & (sec == s)
        if not sel.any():
            continue
        if not sel.any():
            continue
        inside |= sel
        roof = np.where(sel, np.minimum(bA / table, 1.0), roof)
    return inside, roof


def _gem_surface(cry, gx, gy):
    """A smooth per-crystal surface ripple.

    Perfectly flat faces read as computer geometry. This gives every
    crystal its own gentle relief, as a function of the LOCAL coordinates,
    so the albedo (rasterised at 512) and the height (at 256) agree.
    """
    f = cry["ripple"]
    return (np.sin(gx * f[0] + f[3]) * np.sin(gy * f[1] + f[4])
            + 0.5 * np.sin((gx + gy) * f[2] + f[5]))


def _gem_rasterise(crystals, size, amp_fn=None):
    """Rasterise the crystals into mask / roof / normal / tone fields.

    Each crystal is a pyramid over an irregular polygon: the roof height
    is the exact barycentric interpolation of the apex inside the roof
    triangle, the face normal is that triangle's true 3D normal, and a
    truncated apex gives some crystals the flat "table" a real crystal has.
    Where crystals overlap the taller one wins.
    """
    scale = size / 512.0
    mask = np.zeros((size, size), np.float32)
    roof = np.zeros((size, size), np.float32)
    nrm = np.zeros((size, size, 3), np.float32)
    tone = np.zeros((size, size), np.float32)
    altm = np.zeros((size, size), np.float32)
    for cry in crystals:
        gx, gy, xs_abs, ys_abs = _gem_local(cry, size, scale)
        amp = float(amp_fn(cry)) if amp_fn else float(cry["roof"] * scale)
        if amp <= 0.0:
            continue
        inside, prof = _gem_roof_mask(cry, gx, gy, scale)
        if not inside.any():
            continue
        hp = amp * prof + _gem_surface(cry, gx, gy) * cry["rough"] * scale
        hp = np.where(inside, hp, -1e9)
        # the per-face normal
        px = gx - cry["apex"][0] * scale
        py = gy - cry["apex"][1] * scale
        angs = cry["angs"]
        radii = cry["radii"] * scale
        th = (np.arctan2(py, px) + 2 * np.pi) % (2 * np.pi)
        sec = np.clip(np.searchsorted(angs, th, side="right") - 1, 0,
                      len(angs) - 1)
        lnrm = np.zeros(px.shape + (3,), np.float32)
        for s in range(len(angs)):
            sel = (sec == s) & inside
            if not sel.any():
                continue
            s2 = (s + 1) % len(angs)
            B = np.array([radii[s] * np.cos(angs[s]),
                          radii[s] * np.sin(angs[s])], np.float32)
            C = np.array([radii[s2] * np.cos(angs[s2]),
                          radii[s2] * np.sin(angs[s2])], np.float32)
            n = np.cross(np.array([B[0], B[1], -amp], np.float32),
                         np.array([C[0], C[1], -amp], np.float32))
            n = n / max(float(np.linalg.norm(n)), 1e-6)
            if n[2] < 0:
                n = -n
            # each face is tilted a little, so no two faces are parallel
            t = cry["tilt"][s]
            n = np.array([n[0] + t[0], n[1] + t[1], n[2]], np.float32)
            n = n / max(float(np.linalg.norm(n)), 1e-6)
            lnrm[sel] = n
        idx = np.ix_(ys_abs, xs_abs)
        cur_roof = roof[idx]
        take = inside & (hp > cur_roof)
        roof[idx] = np.where(take, hp, cur_roof)
        mask[idx] = np.where(take, 1.0, mask[idx])
        nrm[idx] = np.where(take[..., None], lnrm, nrm[idx])
        tone[idx] = np.where(take, float(cry["tone"]), tone[idx])
        altm[idx] = np.where(take, 1.0 if cry["alt"] else 0.0, altm[idx])
    return {"mask": mask, "roof": roof, "nrm": nrm, "tone": tone,
            "alt": altm}


def _gem_measure_cover(cover):
    """A coverage mask's value on its 256 equivalent.

    20-35% is a property of the SHIPPED tile: the fine crystal class
    survives the 512->256 halving differently from the hero class, so a
    measurement taken at 512 is not a measurement of the shipped tile.
    """
    small = np.asarray(Image.fromarray(
        (cover.astype(np.float32) * 255).astype(np.uint8)).resize(
            (256, 256), Image.LANCZOS)).astype(np.float32) / 255
    return float(small.mean())


def _gem_add_cover(cover, cry, size):
    """Accumulate one crystal's footprint into the coverage mask."""
    scale = size / 512.0
    gx, gy, xs_abs, ys_abs = _gem_local(cry, size, scale)
    inside, _ = _gem_roof_mask(cry, gx, gy, scale)
    if not inside.any():
        return
    cover[np.ix_(ys_abs, xs_abs)] |= inside


# --------------------------------------------------------------------------
# placement
# --------------------------------------------------------------------------
def gem_crystals(alb, name, spec, size_classes, coverage_target,
                 coverage_max, cluster_per, seed="gem"):
    """The seeded list of crystal solids for one gem.

    Clusters of crystals whose centres are biased toward the host rock's
    crevice network, in three size classes. The list is built once and
    used both for the albedo painting and for the height relief, so the
    two agree on where the crystals are.
    """
    S = alb.shape[0]
    from pprdif.channels import _wrap_gauss_np
    rng = np.random.default_rng(seed)
    cav = cavity_field(alb)
    cavw = np.clip(_wrap_gauss_np(cav, S * 0.010) * 1.8, 0, 1)
    tonef = _wrap_gauss_np(rng.random((S, S)).astype(np.float32), S * 0.020)
    tonef = (tonef - tonef.min()) / max(float(tonef.max() - tonef.min()), 1e-6)
    altf = _wrap_gauss_np(rng.random((S, S)).astype(np.float32), S * 0.030)
    altf = (altf - altf.min()) / max(float(altf.max() - altf.min()), 1e-6)
    cls_w = np.array([c[1] for c in size_classes], np.float64)
    cls_cum = np.cumsum(cls_w / cls_w.sum())

    crystals = []
    cover = np.zeros((S, S), bool)
    guard = 0
    relax = 0.0
    while True:
        guard += 1
        if guard > 4000:
            if relax < 0.7:
                relax = min(0.7, relax + 0.2)
                guard = 0
                continue
            break
        cx = float(rng.uniform(0, S))
        cy = float(rng.uniform(0, S))
        bias = 0.30 + 0.70 * float(cavw[int(cy) % S, int(cx) % S]) + relax
        if rng.random() > min(bias, 1.0):
            continue
        u = float(rng.random())
        k = int(np.searchsorted(cls_cum, u))
        k = min(k, len(size_classes) - 1)
        _lab, _w, r_lo, r_hi, roof_lo, roof_hi = size_classes[k]
        spread = float(rng.uniform(r_lo, r_hi)) * 0.45
        for _ in range(int(rng.integers(cluster_per[0], cluster_per[1] + 1))):
            jx = cx + rng.uniform(-spread, spread)
            jy = cy + rng.uniform(-spread, spread)
            r = float(rng.uniform(r_lo, r_hi))
            sides = int(rng.integers(4, 9))
            angs = np.sort(rng.uniform(0, 2 * np.pi, sides))
            # a notched silhouette: the radii vary a lot, so the outline is
            # chipped rather than a clean polygon
            radii = r * rng.uniform(0.80, 1.20, sides)
            tw = float(tonef[int(jy) % S, int(jx) % S])
            ti = int(np.searchsorted(np.cumsum((0.30, 0.50, 0.20)), tw))
            ti = min(ti, 2)
            _cry = {
                "cx": float(jx % S), "cy": float(jy % S),
                "angs": angs, "radii": radii, "K": sides, "tone": ti,
                "alt": bool(altf[int(jy) % S, int(jx) % S] > 0.80),
                "roof": float(rng.uniform(roof_lo, roof_hi)),
                # an offset apex: the faces are not symmetric
                "apex": (float(rng.uniform(-0.12, 0.12)),
                         float(rng.uniform(-0.12, 0.12))),
                # a cleaved table on some crystals, a point on others
                "table": float(rng.uniform(0.72, 1.0)
                               if rng.random() < 0.30 else 1.0),
                # each face is tilted a little
                "tilt": [(float(rng.uniform(-0.05, 0.05)),
                          float(rng.uniform(-0.05, 0.05)))
                         for _ in range(sides)],
                # the gentle surface ripple
                "ripple": (float(rng.uniform(0.05, 0.16)),
                           float(rng.uniform(0.05, 0.16)),
                           float(rng.uniform(0.03, 0.10)),
                           float(rng.uniform(0, 6.3)),
                           float(rng.uniform(0, 6.3)),
                           float(rng.uniform(0, 6.3))),
                "rough": float(rng.uniform(0.03, 0.11)),
            }
            crystals.append(_cry)
            _gem_add_cover(cover, _cry, S)
        # measured after every CLUSTER (one placement iteration): the hero
        # crystals are large, so a coarser check overshoots the band
        # (measured: eight hero crystals can add 15 percentage points)
        reach = _gem_measure_cover(cover)
        if reach >= coverage_target or reach >= coverage_max:
            break
    return crystals, cover


# --------------------------------------------------------------------------
# painting and relief
# --------------------------------------------------------------------------
def gem_paint(alb, name, spec, crystals, fields=None, light=None):
    """Paint the crystals' facets into the host rock.

    Each facet takes its colour from the gem's palette, shifted
    CHROMATICALLY toward the brighter entry where the facet faces the light
    and toward the darker entry where it faces away. The shift must be
    chromatic and not only a brightness change: `flatten_albedo` damps
    luminance contrast to 40% but preserves chromaticity exactly, so a
    facet difference carried only by brightness would be flattened away in
    the shipped tile.

    The crystal also picks up the rock: its lower faces carry the host's
    dust and its rim is weathered, so it reads as a mineral IN the rock
    rather than a shape laid on top of it.
    """
    S = alb.shape[0]
    from pprdif.channels import _wrap_gauss_np
    if fields is None:
        fields = _gem_rasterise(crystals, S)
    mask = fields["mask"]
    nrm = fields["nrm"]
    tone = fields["tone"]
    altm = fields["alt"]
    roof = fields["roof"]
    if light is None:
        light = GEM_LIGHT

    pal = np.array([[int(h[i:i + 2], 16) for i in (1, 3, 5)]
                    for h in spec["palette"]], np.float32) / 255.0
    alt_col = np.array([int(spec["alt"][i:i + 2], 16) for i in (1, 3, 5)],
                       np.float32) / 255.0

    lit = np.clip(nrm @ light, -1.0, 1.0)
    base = pal[np.clip(tone.astype(int), 0, len(pal) - 1)]
    dark = pal[0][None, None, :]
    bright = pal[2][None, None, :]
    mid = np.where(altm[..., None] > 0.5, alt_col[None, None, :], base)
    # the shift spans a FULL palette step, so the facets separate strongly
    # and chromatically: a shadowed facet goes to the darker entry, a lit
    # one to the brighter entry
    lower = np.where(tone[..., None] < 0.5, dark * 0.80, dark)
    upper = np.where(tone[..., None] > 0.5, bright,
                     np.where(tone[..., None] < 0.5, mid, bright * 1.10))
    w = np.clip((lit + 0.10) / 0.55, 0.0, 1.0)[..., None]
    col = lower * (1 - w) + upper * w
    col = np.clip(col * (0.86 + 0.28 * (lit + 1.0) * 0.5)[..., None], 0, 1)
    # the glint: a tight specular highlight on the faces that point at the
    # light. It is the cue that reads as "crystal" rather than as a flat
    # polygon, and it survives the flatten because it is chromatic.
    glint = np.clip(lit, 0, 1) ** 26
    col = np.clip(col + glint[..., None] * 0.55, 0, 1)
    # a crystal edge: where the facet normal changes, a bright rim
    gx = np.abs(np.roll(nrm[..., 0], 1, 1) - nrm[..., 0])
    gy = np.abs(np.roll(nrm[..., 1], 1, 0) - nrm[..., 1])
    edge = np.clip((gx + gy) * 3.0, 0, 1) * mask
    col = np.clip(col + edge[..., None] * 0.18, 0, 1)
    # the rock's dust settles on the crystal's lower faces, and its rim is
    # weathered: the crystal is not a clean shape laid on the rock
    peak = max(float(roof.max()), 1e-6)
    low = np.clip(1.0 - roof / peak, 0, 1)[..., None]
    host = alb.reshape(-1, 3).mean(0)[None, None, :]
    col = col * (1.0 - 0.45 * low) + host * (0.45 * low)
    # The composite alpha stays BINARY and there is deliberately NO tint
    # halo and NO feather: measured on the shipped pack, softening the
    # boundary (or chipping the outline) reads as a colour STAIN to the
    # diffusion model, which then blends the crystal away. The model keys
    # on the crisp boundary contrast to keep the crystal an object; the
    # boundary is merged AFTER the augment, on the augmented tile's own
    # pixels (see gem_embed_apron).
    k = (mask * 0.97)[..., None]
    out = np.clip(alb * (1.0 - k) + col * k, 0, 1)
    out = np.clip(_wrap_gauss_np(out, 0.45) * 0.3 + out * 0.7, 0, 1)
    return out.astype(np.float32), fields


def gem_relief(crystals, h_solved, fields=None, size=None):
    """The crystals' height contribution at the shipped size.

    The crystal is a plug set into the rock: its base is the rock face
    under it and its roof rises from there to the apex. The roof is raised
    per crystal until the apex clears the surrounding rock face, so a
    crystal in a deep crevice is taller rather than buried.

    Inside the footprint the crystal REPLACES the solved height — the solve
    fits itself to the painted facets, so adding on top would double-count
    the geometry — but the ROCK still wins wherever it is higher than the
    crystal. That is what sets the crystal into the rock: the rock's relief
    interrupts the crystal's lower faces instead of the crystal floating on
    top of a flat slab.
    """
    size = size or h_solved.shape[0]
    std_h = float(h_solved.std())

    def seat(cry):
        cx = int(cry["cx"] * size / 512.0) % size
        cy = int(cry["cy"] * size / 512.0) % size
        r = int(max(cry["radii"]) * size / 512.0) + 3
        # the seating neighbourhood must WRAP like the rasteriser: clamping
        # the patch at the tile edge gave an edge crystal a different roof
        # amplitude than the same crystal in the interior (measured: a
        # 10.99 final-height difference between the two).
        d = np.arange(-r, r + 1)
        ys = (cy + d) % size
        xs = (cx + d) % size
        patch = h_solved[np.ix_(ys, xs)]
        base = float(h_solved[cy, cx])
        rim = float(patch.max())
        roof_px = cry["roof"] * 0.5        # the 512 source -> 256 shipped
        amp = GEM_ROOF_SCALE * roof_px * std_h
        amp = max(amp, (rim - base) * 1.2 + GEM_CLEARANCE)
        return base, amp

    for cry in crystals:
        base, amp = seat(cry)
        cry["base"] = base
        cry["amp"] = amp

    fields = _gem_rasterise(crystals, size,
                             amp_fn=lambda c: float(c["amp"]))
    mask = fields["mask"]
    # the crystal's own surface: its base plus the roof
    crystal_h = _gem_base_field(crystals, size) + fields["roof"]
    # the rock wins wherever it is higher: the crystal is set INTO it
    out = np.where(mask > 0.5, np.maximum(h_solved, crystal_h), h_solved)
    # the contact groove: a dip in the ROCK around the crystal, so the
    # height field embeds it too. (Subtracting it from crystal_h was dead
    # code — crystal_h is only used inside the mask, and the groove ring
    # lives outside it.)
    rim = np.clip(_gem_dilate(mask, 2.0) - mask, 0, 1)
    out = np.where(mask > 0.5, out, out - rim * (GEM_ROOF_SCALE * 1.6 * std_h))
    return out.astype(np.float32), mask


def gem_embed_apron(alb: np.ndarray, crystals: List[dict], seed: int,
                    size: int = None) -> np.ndarray:
    """Merge the crystals into the AUGMENTED rock (applied after the GPU).

    Procedural merge features painted BEFORE the augment do not survive:
    the diffusion model keeps a crystal only while its boundary contrast is
    crisp, and any procedural softening — a feathered alpha, a tint halo, a
    rock chip biting the silhouette — is read as a colour stain and blended
    away (measured three times). The vein ores hit the same wall and solved
    it the same way: their relief is applied AFTER the augment, so the model
    never sees it.

    So the embedding is applied here, on the augmented tile, using that
    tile's OWN pixels: rock-coloured dabs sampled from just outside the
    crystal are stamped over its outer rim, gem-coloured dabs sampled from
    inside are stamped onto the adjacent rock, and the contact is darkened
    by the rock's own texture contrast. Both sides of the boundary then
    carry the model's detail, which is what merges them.

    Wrap-safe and deterministic: every index is taken modulo the tile, and
    the placement is seeded.
    """
    S = size or alb.shape[0]
    from pprdif.channels import _wrap_gauss_np
    fields = _gem_rasterise(crystals, S)
    mask = (fields["mask"] > 0.5).astype(np.float32)
    own = mask.copy()
    rk = 1.0 - mask
    # local colours, both measured on the AUGMENTED tile
    gw = _wrap_gauss_np(mask, 5.0)
    gem_col = _wrap_gauss_np(alb * mask[..., None], 5.0) / \
        np.maximum(gw, 1e-3)[..., None]
    rw = _wrap_gauss_np(rk, 5.0)
    rock_col = _wrap_gauss_np(alb * rk[..., None], 5.0) / \
        np.maximum(rw, 1e-3)[..., None]
    out = alb.copy()
    # the contact crevice: a narrow dark ring just outside the rim,
    # modulated by the rock's own texture contrast, so it reads as the
    # rock's crevice and not as a drawn outline
    rim = np.clip(_gem_dilate(mask, 2.0) - mask, 0, 1)
    detail = np.clip(np.abs(alb - rock_col).mean(-1) * 4.0, 0.0, 1.0)
    out = np.clip(out * (1.0 - (0.30 * rim * (0.35 + 0.65 * detail))[..., None]),
                  0, 1)
    # dabs: rock ON the crystal rim, gem ON the adjacent rock. Each is a
    # soft-edged disc of the LOCAL colour from the augmented tile, stamped
    # with a radial alpha so it settles in rather than reading as paint.
    rng = np.random.default_rng(seed)
    pts = np.argwhere(rim > 0.5)
    if len(pts):
        def stamp(cy, cx, r, col, own_value):
            yy, xx = np.mgrid[-r:r + 1, -r:r + 1]
            d = np.hypot(yy, xx) / max(r, 1)
            # a flat-topped profile: the dab is mostly its own colour, so
            # the rock side of the boundary carries real rock pixels, and
            # only its outer edge fades
            a = np.clip((1.20 - d) / 0.60, 0.0, 1.0) * 0.90
            sel = a > 0.02
            ys = (cy + yy[sel]) % S
            xs = (cx + xx[sel]) % S
            aa = a[sel][:, None]
            jit = 0.88 + 0.24 * rng.random((sel.sum(), 1)).astype(np.float32)
            dab = np.clip(col[None, :] * jit, 0, 1)
            out[ys, xs] = np.clip(out[ys, xs] * (1 - aa) + dab * aa, 0, 1)
            # constituent ownership follows the pixels, BLENDED by the
            # dab's own alpha: a soft dab moves ownership partway and a
            # solid dab takes it, so the channel writers (gloss, emission,
            # transmission) agree with the colour instead of keying on the
            # pre-apron crystal mask
            a1 = aa[:, 0]
            own[ys, xs] = own[ys, xs] * (1.0 - a1) + own_value * a1

        n_rock = min(len(pts), max(24, int(len(crystals) * 3)))
        for _ in range(n_rock):
            i = int(rng.integers(0, len(pts)))
            cy, cx = int(pts[i, 0]), int(pts[i, 1])
            stamp(cy, cx, int(rng.integers(1, 4)), rock_col[cy, cx], 0.0)
        n_gem = min(len(pts), max(16, int(len(crystals) * 2)))
        for _ in range(n_gem):
            i = int(rng.integers(0, len(pts)))
            cy, cx = int(pts[i, 0]), int(pts[i, 1])
            # step outward, away from the crystal, so the gem spills INTO rock
            sy = (cy + int(rng.integers(-3, 4))) % S
            sx = (cx + int(rng.integers(-3, 4))) % S
            stamp(sy, sx, int(rng.integers(1, 3)), gem_col[cy, cx], 1.0)
    return np.clip(out, 0, 1).astype(np.float32), own


def _gem_base_field(crystals, size):
    """The rock face each crystal is seated on, gathered into the tile."""
    base = np.zeros((size, size), np.float32)
    scale = size / 512.0
    for cry in crystals:
        gx, gy, xs_abs, ys_abs = _gem_local(cry, size, scale)
        inside, _ = _gem_roof_mask(cry, gx, gy, scale)
        if not inside.any():
            continue
        idx = np.ix_(ys_abs, xs_abs)
        base[idx] = np.where(inside, float(cry.get("base", 0.0)),
                              base[idx])
    return base


# --------------------------------------------------------------------------
# iconic ore/crystal identities — readability beats geology
# --------------------------------------------------------------------------
# Popular culture recognition is the point here: uranium reads as vivid green
# crystal clusters, copper as verdigris + native-copper facets, iron as
# rust-orange facets, wolframite as cold steel-blue, and the crystal family
# gets larger, higher-contrast facets in its own hue.
#
# The registry is now an INDEX of the two mineral models: the five ores are
# cavity veins (their colours live in ORE_VEIN) and the eight gems are
# faceted solids (their colours live in GEM_SPEC). The mineral relief is
# applied AFTER the GPU augment (so the augment never sees it) and BEFORE
# the downscale/flatten; it therefore also drives the derived
# normal/height/AO maps.
SIGNATURE = {
    "uranium_ore": dict(mode="vein"),
    "autunite": dict(mode="vein"),
    "copper_ore": dict(mode="vein"),
    "iron_ore": dict(mode="vein"),
    "wolframite": dict(mode="vein"),
    "azurite": dict(mode="gem"),
    "fluorite": dict(mode="gem"),
    "crystal": dict(mode="gem"),
    "clear_quartz": dict(mode="gem"),
    "diamond": dict(mode="gem"),
    "emerald": dict(mode="gem"),
    "ruby": dict(mode="gem"),
    "sulfur": dict(mode="gem"),
}


# --------------------------------------------------------------------------
# shading inversion: adopt a height whose relighting reproduces the source
# --------------------------------------------------------------------------
# Materials whose lit render must reveal the structure the albedo depicts.
# SIGNATURE is the crystal/ore shard set; salt is the other visible offender.
PHASE1 = set(SIGNATURE) | {"salt"}

# v10's shipped 22/63 adoption set, pinned so the 256px re-solve keeps the
# already-reviewed decision instead of re-gating on resolution-dependent
# correlation noise.  (13 SIGNATURE + salt + 8 rock/metal winners.)
ADOPTED_V10 = set(SIGNATURE) | {"salt", "ash", "basalt", "bedrock", "copper",
                                "dirt", "gypsum", "pumice", "shale"}

# Split between the albedo-derived low/mid bands and the solver's high band
# when restoring structure into an adopted height (pixels at TEX_SIZE).
LOWMID_SIGMA = 8.0

# Flat-shaded fluids/gases have no authored relief to reveal; a correlation
# win there is the solver fitting colour gradients, not surface structure.
# The plan's review focus requires them to keep v6.
NO_RELIEF = set(GASES) | {n for n, f in FAMILY_OF.items()
                          if f == "water"}

_SHADING_ROWS: List[Dict] = []


def decide_adopt(name: str, c: float, c0: float) -> bool:
    """Objective gate between the solved height and the v6 height.

    Phase-1 materials adopt whenever the solve is non-degenerate; the rest
    only when it beats v6 by a clear margin *and* is a good fit in absolute
    terms, so the stone families cannot regress on a noisy correlation.
    Flat fluids/gases are excluded outright.
    """
    if name in NO_RELIEF:
        return False
    if not np.isfinite(c) or c < 0.10:
        return False
    if name in PHASE1:
        return True
    return bool(c >= c0 + 0.10 and c >= 0.5)


def _height_lowpass(height: np.ndarray, sigma: float) -> np.ndarray:
    """Exactly periodic 2-D filter for restored height bands.

    The shared image blur pads three sigmas before OpenCV's wider kernel;
    that leaves a small reflected-edge contribution. FFT filtering makes
    this restoration translation-equivariant without changing v6 materials.
    """
    height = np.asarray(height, np.float32)
    y = np.fft.fftfreq(height.shape[0])[:, None]
    x = np.fft.rfftfreq(height.shape[1])[None, :]
    transfer = np.exp(-2.0 * (np.pi * sigma) ** 2 * (x * x + y * y))
    return np.fft.irfft2(np.fft.rfft2(height) * transfer,
                        s=height.shape).astype(np.float32)


def _mineral_footprint(source: np.ndarray, albedo: np.ndarray) -> np.ndarray:
    """Shared source-derived mineral region for relief, gloss and emission."""
    # Saturation separates coloured faces from a neutral rock matrix even
    # when their values match. Raw RGB range underweights dark minerals.
    chroma = np.maximum(
        np.ptp(source, axis=-1) / np.maximum(source.max(-1), 1e-3),
        np.ptp(albedo, axis=-1) / np.maximum(albedo.max(-1), 1e-3))
    floor, ceiling = np.percentile(chroma, [10, 90])
    span = float(ceiling - floor)
    if span < 1e-5:
        floor, ceiling = float(chroma.min()), float(chroma.max())
        span = ceiling - floor
    if span < 1e-5:
        return np.zeros(source.shape[:2], np.float32)

    return _height_lowpass(np.clip((chroma - floor) / span, 0, 1), 0.8)


def _mineral_height(source: np.ndarray, albedo: np.ndarray,
                    h_v6: np.ndarray, recessed: bool = False) -> np.ndarray:
    """Raise chromatic mineral regions already present in the source pair.

    Luminance alone misses equal-value ore veins and gems. Chroma supplies
    their footprint, while the source/albedo shading residual supplies the
    facet interiors. No new shapes or random fields are introduced. Wrapped
    smoothing rounds the existing boundaries into resolvable slopes.

    With `recessed=True` the mineral fills the cavity's floor instead of
    standing proud of the matrix: inside the colour footprint the
    substrate's grooves are replaced by the low-passed bed pushed slightly
    below the surrounding rock face, so a vein reads as mineral exposed in
    a fracture rather than a growth. The default (`False`) keeps the raised
    crystal behaviour unchanged.
    """

    footprint = _mineral_footprint(source, albedo)
    lum_i = gray(source)
    lum_a = gray(albedo)
    shading = np.log(np.maximum(lum_i, 1e-3) / np.maximum(lum_a, 1e-3))
    shading = shading - _height_lowpass(shading, 8.0)
    spread = max(float(np.percentile(np.abs(shading), 95)), 1e-4)
    facets = np.tanh(shading / spread)

    relief = footprint * (1.0 + 0.35 * facets)
    relief -= relief.mean()
    # The existing analytic depth supplies the scale; a flat equal-value
    # source still needs relief for its visible chromatic inclusions.
    amplitude = max(float(np.std(h_v6)), 0.25)
    if recessed:
        # The mineral fills the cavity floor: it sits at or slightly below
        # the surrounding rock face, it does not bulge out of it. The bed
        # carries the broad cavity shape; the boundary keeps the footprint's
        # smoothed slope, so the recess is a resolvable grade, not a step.
        bed = _height_lowpass(h_v6, 8.0)
        floor = bed - 0.5 * amplitude * footprint
        out = h_v6 * (1.0 - footprint) + floor * footprint
        return (out - out.mean()).astype(np.float32)
    # A mineral face replaces the substrate's grooves inside its existing
    # colour footprint. Retain the broad bed and use source shading for the
    # face interior; carrying rock grain through the face makes a decal.
    bed = _height_lowpass(h_v6, 8.0)
    out = h_v6 * (1.0 - footprint) + bed * footprint + 2.0 * amplitude * relief
    return (out - out.mean()).astype(np.float32)


def _restore_lowmid(h_solved: np.ndarray, h_v6: np.ndarray,
                    sigma: float = LOWMID_SIGMA) -> np.ndarray:
    """Composite albedo-derived low/mid structure into a solved height.

    The shading-inversion solve recovers the high-frequency relief that
    relights the flat albedo, but a single global light cannot tell broad
    shading apart from broad height: its low/mid bands carry large amplitude
    that is essentially uncorrelated with the source albedo and reads as
    spurious swelling.  Keep the solved high band, replace the low band with
    the v6 analytic (albedo-derived) low band, amplitude-matched to the solved
    band so the depth budget is unchanged, then rescale to the solved normal
    magnitude.  Strictly toroidal and deterministic.
    """
    from pprdif.shading_inversion import normal_magnitude, scale_to_mag

    hs = np.asarray(h_solved, np.float32)
    hv = np.asarray(h_v6, np.float32)
    hs = hs - hs.mean()
    hv = hv - hv.mean()
    lo_s = _height_lowpass(hs, sigma)
    lo_v = _height_lowpass(hv, sigma)
    hi_s = hs - lo_s
    # only the *shape* comes from the source; the solved band sets the depth
    lo_v = lo_v * (lo_s.std() / max(lo_v.std(), 1e-8))
    out = lo_v + hi_s
    out = out - out.mean()
    mag = normal_magnitude(hs)
    if mag > 1e-6 and normal_magnitude(out) > 1e-6:
        out = scale_to_mag(out, mag)
    return (out - out.mean()).astype(np.float32)


def adopt_height(name: str, I128: np.ndarray, rho128: np.ndarray,
                 h_v6: np.ndarray, anchor: float,
                 pinned: Optional[bool] = None,
                 restore_lowmid: bool = False
                 ) -> Tuple[np.ndarray, Dict]:
    """Solve the shading-inversion height and gate it against v6.

    `I128` is the detailed pre-flatten source at the shipped size, `rho128`
    the flat albedo it is flattened into, `h_v6` the current analytic height
    and `anchor` the default pack's mean |n.xy| for this material.  The
    solved height is magnitude-clamped to a sane band around the anchor so a
    pathological solve cannot spike a tile.

    With `restore_lowmid` an adopted solve gets its low/mid bands replaced by
    the albedo-derived v6 structure (see `_restore_lowmid`); non-adopted
    materials already ship the v6 height and are untouched. Chromatic
    ore/gem footprints and source shading supply final feature relief after
    inversion so equal-value veins cannot vanish in its luminance objective.
    """
    from pprdif.shading_inversion import (
        hp_prior, normal_magnitude, relight_corr, scale_to_mag, solve_height,
    )
    anchor = float(anchor) if anchor and anchor > 0 else 0.235
    h_v6 = np.asarray(h_v6, np.float32)
    h_v6 = h_v6 - h_v6.mean()
    prior_mag = min(2.0 * anchor, 0.50)
    prior = hp_prior(I128, rho128, prior_mag)
    h = solve_height(I128, rho128, h_v6, iters=3, lam=0.6, smooth=0.7,
                     prior=prior)
    m = normal_magnitude(h)
    if m < 0.6 * anchor:
        h = scale_to_mag(h, 0.6 * anchor)
    elif m > 1.6 * anchor:
        h = scale_to_mag(h, 1.6 * anchor)
    h = h - h.mean()
    c = float(relight_corr(h, I128, rho128))
    c0 = float(relight_corr(h_v6, I128, rho128))
    # `pinned` carries the reviewed v10 decision through the 256px re-solve;
    # without it (tests, ad-hoc calls) the objective gate runs as before.
    adopted = decide_adopt(name, c, c0) if pinned is None else bool(pinned)
    out = h if adopted else h_v6
    restored = bool(adopted and restore_lowmid)
    recessed_vein = False
    crystal_relief = False
    if restored:
        out = _restore_lowmid(out, h_v6)
        if name in SIGNATURE:
            # Apply chromatic feature relief after inversion: its luminance
            # objective cannot recover equal-value veins, especially narrow
            # ones lost by the low-band filter. Preserve the solved slope
            # budget. A flat solve has no budget to preserve; keep the
            # analytic amplitude rather than amplifying a sparse vein to an
            # unattainable tile-wide average slope.
            mode = SIGNATURE[name].get("mode")
            recessed_vein = mode == "vein"
            # a gem's relief is its MODELLED crystal solid, added after the
            # solve; the chroma footprint would only raise a flat colour
            # patch, which is the defect the crystal model removes
            crystal_relief = mode == "gem"
            target_mag = normal_magnitude(h)
            if not crystal_relief:
                out = _mineral_height(I128, rho128, out, recessed=recessed_vein)
            if target_mag > 1e-6 and normal_magnitude(out) > 1e-6:
                out = scale_to_mag(out, target_mag)
    c_out = float(relight_corr(out, I128, rho128))
    info = {"material": name, "phase1": name in PHASE1,
            "adopted": bool(adopted), "pinned": pinned is not None,
            "corr_solved": round(c, 4), "corr_v6": round(c0, 4),
            "delta": round(c - c0, 4),
            "corr_out": round(c_out, 4),
            "lowmid_restored": restored,
            "mineral_relief": bool(restored and name in SIGNATURE),
            "recessed_vein": bool(restored and recessed_vein),
            "crystal_relief": bool(restored and crystal_relief),
            "magnitude": round(float(normal_magnitude(out)), 4),
            "anchor": round(anchor, 4)}
    _SHADING_ROWS.append(info)
    return out, info


def write_shading_report() -> None:
    """Persist the per-material gate decision next to the pack manifest."""
    if not _SHADING_ROWS:
        return
    os.makedirs(OUT, exist_ok=True)
    rows = sorted(_SHADING_ROWS, key=lambda r: r["material"])
    json.dump({"materials": rows,
               "adopted": sum(1 for r in rows if r["adopted"]),
               "evaluated": len(rows)},
              open(os.path.join(OUT, "shading_inversion_report.json"), "w"),
              indent=2)


def write_extras(name: str, alb: np.ndarray, target_hex: str,
                 rough_base: float = 0.8,
                 opacity_src: Optional[np.ndarray] = None,
                 h: Optional[np.ndarray] = None,
                 mineral_mask: Optional[np.ndarray] = None) -> int:
    """Emit the 10 sidecar PBR channels + descriptor TOMLs per material.

    ao / cavity / fog / height / opacity / roughness / transmittance /
    wetness as `data` (linear gray), material_id as `color` labels,
    emissive as `color` glow. Engine side these are NOT registered in
    pack.toml (the manifest is near the 64 KiB cap); one descriptor file
    sits beside each PNG so a later consumer registers it with a
    two-line manifest entry. Returns the number of channels written.
    """
    size = TEX_SIZE
    count = 0
    for suffix, data in [
        ("_ao", gray_rgba(ao_data(alb, h), size)),
        ("_cavity", gray_rgba(cavity_data(alb, h), size)),
        ("_fog", gray_rgba(fog_data(name, size), size)),
        ("_height", gray_rgba(height_data(alb, h), size)),
        ("_roughness", gray_rgba(
            roughness_data(
                wrap_shrink((alb * 255).astype(np.uint8), size).astype(np.float32) / 255
                if mineral_mask is not None else alb,
                rough_base, name=name, h=h, mineral_mask=mineral_mask), size)),
        ("_transmittance", gray_rgba(
            transmittance_data(alb, name, mineral_mask=mineral_mask), size)),
        ("_wetness", gray_rgba(wetness_data(alb, name, h), size)),
    ]:
        save_extra(name, suffix, data, "data")
        count += 1

    def color_rgba(rgb: np.ndarray) -> np.ndarray:
        rgb = (np.clip(rgb, 0, 1) * 255).astype(np.uint8)
        if rgb.shape[:2] != (size, size):
            rgb = wrap_shrink(rgb, size)
        a = np.full((size, size, 1), 255, np.uint8)
        return np.concatenate([rgb, a], -1)

    em_albedo = (wrap_shrink((alb * 255).astype(np.uint8), size).astype(np.float32) / 255
                  if mineral_mask is not None else alb)
    em = emissive_data(em_albedo, name, target_hex, mineral_mask=mineral_mask)
    if em is None:
        em = np.zeros((size, size, 3), np.float32)
    save_extra(name, "_emissive", color_rgba(em), "color")
    count += 1

    save_extra(name, "_material_id",
               color_rgba(material_id_data(alb, h, name)), "color")
    count += 1

    op = opacity_data(wrap_shrink(
        (np.clip(opacity_src if opacity_src is not None else alb,
                 0, 1) * 255).astype(np.uint8), size
    ).astype(np.float32) / 255)
    op_u8 = (op * 255).astype(np.uint8)
    op_rgba = np.concatenate([
        np.stack([op_u8] * 3, -1), op_u8[..., None]], -1)
    save_extra(name, "_opacity", op_rgba, "data")
    count += 1
    return count


def save_extra(name: str, suffix: str, u8rgba: np.ndarray,
               interpretation: str) -> None:
    out_b = os.path.join(PACK, "textures")
    Image.fromarray(u8rgba).save(
        os.path.join(out_b, f"{name}{suffix}.png"))
    desc = os.path.join(
        out_b,
        f"asset-texture_{interpretation}_textures_{name}{suffix}_png.toml")
    if not os.path.exists(desc):
        open(desc, "w").write(
            "schema_version = 1\n"
            f'source = "textures/{name}{suffix}.png"\n'
            f'interpretation = "{interpretation}"\n'
            'mip_policy = "mitchell"\n'
            "full_chain = true\n"
            "high_quality = false\n"
            "preserve_coverage = false\n"
            "alpha_cutoff = 0.5\n")


def parse_color(path: str) -> Optional[str]:
    m = re.search(r'color_rgba = "([0-9A-F]{8})"', open(path).read())
    return m.group(1) if m else None


def parse_es(path: str) -> float:
    m = re.search(r'emissive_strength = ([0-9.]+)', open(path).read())
    return float(m.group(1)) if m else 0.0


def parse_rough(path: str) -> float:
    m = re.search(r'roughness = ([0-9.]+)', open(path).read())
    return float(m.group(1)) if m else 0.8


def game_swatch(name: str) -> str:
    """The game's own material colour, from the default pack's TOML.

    The shipped swatch is 45% of this plus 55% of the texture mean, so
    this is the half that stays anchored to the game's declared colour.
    """
    path = os.path.join(DEFAULT, "materials", f"asset-material_{name}.toml")
    return "#" + (parse_color(path) or "ABABABFF")[:6]


def game_alpha_mode(name: str) -> str:
    """The game's declared alpha mode: "blend" (translucent) or "opaque".

    The gems' translucency follows this rather than their family: the
    gems' family is now `dark_rock` (their host is rock), but `azurite`
    and `sulfur` are declared opaque by the game and must not become
    translucent.
    """
    path = os.path.join(DEFAULT, "materials", f"asset-material_{name}.toml")
    m = re.search(r'alpha_mode = "(\w+)"', open(path).read())
    return m.group(1) if m else "opaque"


def render(small: np.ndarray, swatch: np.ndarray) -> np.ndarray:
    """Reproduce the engine's albedo composite (sRGB out).

    `grid_tiles.slang` `normalizeVisibleAlbedo` returns
    `tint.rgb * albedo.rgb` with the tint decoded from the material's
    `color_rgba`, so the shipped swatch MULTIPLIES the tile at render
    time. Colour decisions must be measured here, not only in the
    authored albedo.

    `swatch` is the sRGB swatch as a float RGB triple in [0, 1].
    """
    def _to_linear(x):
        x = np.asarray(x, np.float32)
        return np.where(x <= 0.04045, x / 12.92, ((x + 0.055) / 1.055) ** 2.4)

    def _to_srgb(x):
        x = np.clip(np.asarray(x, np.float32), 0.0, 1.0)
        return np.where(x <= 0.0031308, x * 12.92,
                        1.055 * np.power(x, 1 / 2.4) - 0.055)

    lin = _to_linear(small)
    mean = lin.reshape(-1, 3).mean(0)
    norm = np.clip(mean + (lin - mean) * 2.0, 0, 1)
    tint = _to_linear(np.asarray(swatch, np.float32))
    return _to_srgb(np.clip(norm * tint, 0, 1))


def family_albedo(fam: str, orig: str) -> np.ndarray:
    if orig in AUTHORED_SURFACES:
        source = Image.open(os.path.join(DEFAULT, "textures", orig + ".png")).convert("RGB")
        return (np.asarray(source.resize((512, 512), Image.Resampling.BICUBIC),
                           np.float32) / 255, "authored-default")
    if fam in NEW_FAMILIES:
        cand = [os.path.join(ANCHORS, f"{fam}_variant_{i}.png") for i in
                range(2)] + [os.path.join(ANCHORS, f"{fam}_master.png")]
        i = min(h32(orig) % 3, 2)
        p = cand[i]
        mode = "diffusion-variant" if i < 2 else "diffusion-master"
        if not os.path.exists(p):
            p = os.path.join(ANCHORS, f"{fam}_master.png")
            mode = "diffusion-master"
        if os.path.exists(p):
            a = load_rgb(p)
        else:
            # no GPU anchor yet (e.g. --no-gpu plumbing): luminance source
            from pprlib.quality import load_spec
            sp = os.path.join(HERE, "output_diff", "cache",
                              f"{NEW_FAMILIES[fam]['src']}_master.png")
            a = match_lum(load_rgb(sp), load_spec()["materials"][fam])
            a = np.rot90(a, (h32(orig) >> 3) % 4)
            return np.clip(a, 0, 1).astype(np.float32), "fallback-tint"
    else:
        # canonical families: 4 diffused micro-variants + diffused master
        v = os.path.join(HERE, "output_diff", "variants", fam,
                         f"variant_{h32(orig) % 4}.png")
        a = load_rgb(v if os.path.exists(v) else os.path.join(
            HERE, "output_diff", "cache", f"{fam}_master.png"))
        mode = "diffusion-variant"
    # deterministic geometric variation per material: rot/flip/transpose
    # are tiling-safe and widen the per-material state space
    k = (h32(orig) >> 3) % 4
    if k:
        a = np.rot90(a, k)
    if (h32(orig) >> 9) & 1:
        a = a[:, ::-1]
    if (h32(orig) >> 13) & 1:
        a = a.swapaxes(0, 1)
    return np.ascontiguousarray(a), mode


def export_material(name: str, toml_path: str, sampler=None,
                    aug_candidates: int = 2) -> Dict:
    from pprdif.channels import _seam_blend
    fam = FAMILY_OF[name]
    target = parse_color(toml_path) or "ABABABFF"
    game_hex = "#" + target[:6]
    spec = SIGNATURE.get(name, {})
    if spec.get("mode") == "vein":
        # the host is a STAINED rock: it carries the ore's hue at low
        # chroma so the tile reads as that ore at gameplay distance.
        rgbhex = ORE_VEIN[name]["stain"]
    elif name in GEM_SET:
        # the host is a dark rock carrying a FAINT tint of the gem's own
        # hue, so the tile reads as rock with that mineral in it
        rgbhex = GEM_SPEC[name]["host"]
    else:
        rgbhex = game_hex
    chips = [rgbhex,
             _chip_scale(rgbhex, 0.62),
             _chip_scale(rgbhex, 1.30),
             _chip_scale(rgbhex, 0.42)]
    src, mode = family_albedo(fam, name)
    if name not in AUTHORED_SURFACES:
        src = vary_structure(src, name)
    if name in AUTHORED_SURFACES:
        # Neutral authored plates/blocks need pigment tinting, not the
        # natural-family hue/saturation and palette remapping path.
        value = gray(src)
        tint = hex_mean(rgbhex) / 255.0
        alb = np.clip(value[..., None] / max(float(value.mean()), 1e-4) * tint, 0, 1)
    else:
        alb = retint(src, rgbhex, chips, lum_abs=name in GASES, seed_key=name)

    crystals = None
    gem_own = None
    if name in AUTHORED_SURFACES:
        aug_mode = "authored-preserved"
    else:
        alb = wear_layers(alb, name)
        # The crystals are painted BEFORE the GPU augment, so the diffusion
        # model adds its detail over them too: the crystals then carry the
        # same micro-detail as the rock they sit in, instead of reading as
        # clean procedural polygons pasted onto an authored surface.
        if name in GEM_SET:
            crystals, _cover = gem_crystals(
                alb, name, GEM_SPEC[name], GEM_SIZE_CLASSES,
                GEM_COVERAGE_TARGET, GEM_COVERAGE_MAX, GEM_CLUSTER_PER,
                seed=h32("gem" + name))
            alb, _fields = gem_paint(alb, name, GEM_SPEC[name], crystals)
        alb, aug_mode = gpu_augment(sampler, alb, name, rgbhex,
                                    candidates=aug_candidates)
        if name in GEM_SET and crystals is not None:
            # AFTER the augment, on the augmented tile's own pixels: a
            # procedural merge painted before the model reads as a colour
            # stain and is blended away (measured), so the embedding
            # features are painted on top of what the model produced.
            alb, gem_own = gem_embed_apron(
                alb, crystals, h32("apron" + name))
    opacity_src = alb
    vein_mask = None
    if spec.get("mode") == "vein":
        # the vein relief is applied AFTER the augment, so the augment never
        # sees it; the painted footprint is kept for the channel writers
        alb, vein_mask = ore_veins(alb, name, ORE_VEIN[name],
                                   return_mask=True)
    alb_small_src = np.asarray(Image.fromarray(
        (alb * 255).astype(np.uint8)).resize(
            (TEX_SIZE, TEX_SIZE), Image.LANCZOS)
    ).astype(np.float32) / 255
    # (I, rho) pair the shading inversion sees: the detailed source after the
    # tiling seam blend, and the flat albedo it is flattened into.
    I_src = _seam_blend(alb_small_src, band=3)
    alb_small = flatten_albedo(I_src)
    import cv2
    from pprdif.channels import height_from_albedo, normal_depth_target
    h_v6 = cv2.resize(height_from_albedo(alb), (TEX_SIZE, TEX_SIZE),
                      interpolation=cv2.INTER_AREA)
    anchor = normal_depth_target(os.path.join(DEFAULT, "textures"), name)
    h_gate, gate = adopt_height(name, I_src, alb_small, h_v6, anchor,
                                pinned=name in ADOPTED_V10,
                                restore_lowmid=True)
    # One height for every height-derived channel: the normal, AO, cavity,
    # wetness and the shipped _height all read this exact field, so AO cannot
    # drift away from the height.
    h_out = h_gate if gate["adopted"] else h_v6
    gem_mask = None
    if crystals is not None:
        # the crystal solids are modelled geometry, not a colour region:
        # their relief is added to the height field after the solve, which
        # cannot represent a faceted solid
        h_out, gem_mask = gem_relief(crystals, h_out)
    out_b = os.path.join(PACK, "textures")
    rgba = np.concatenate([
        (alb_small * 255).astype(np.uint8),
        np.full((TEX_SIZE, TEX_SIZE, 1), 255, np.uint8)], -1)
    Image.fromarray(rgba).save(os.path.join(out_b, f"{name}.png"))
    npath = os.path.join(out_b, f"{name}_normal.png")
    Image.fromarray(normal_rgba(
        alb, TEX_SIZE, os.path.join(DEFAULT, "textures"), name,
        h=h_out, calibrate=not gate["adopted"])).save(npath)
    # Report what SHIPS, not what the solve produced: the encoded normal is
    # measured after the gem relief composition, in the same convention as
    # the anchor. Adopted materials now land inside the clamp band instead
    # of shipping ~2.6x the reference relief.
    _enc = np.asarray(Image.open(npath).convert("RGB"), np.float32) / 255.0
    _enc = _enc * 2.0 - 1.0
    gate["normal_mean"] = round(
        float(np.hypot(_enc[..., 0], _enc[..., 1]).mean()), 4)
    gate["normal_anchor"] = round(float(anchor), 4)
    gate["gate"] = "pinned-override" if gate.get("pinned") else "objective"
    # Channels follow the material that actually OWNS each pixel after
    # composition: the vein's painted footprint, the apron-adjusted crystal
    # ownership, or (fallback) the luminance footprint.
    mineral_mask = None
    if name in GLOW_METALS and vein_mask is not None:
        mineral_mask = cv2.resize(vein_mask.astype(np.float32),
                                  (TEX_SIZE, TEX_SIZE),
                                  interpolation=cv2.INTER_AREA)
    elif gem_own is not None:
        mineral_mask = cv2.resize(gem_own.astype(np.float32),
                                  (TEX_SIZE, TEX_SIZE),
                                  interpolation=cv2.INTER_AREA)
    channels = write_extras(name, alb, rgbhex, parse_rough(toml_path),
                            opacity_src=opacity_src, h=h_out,
                            mineral_mask=mineral_mask)
    # the shipped swatch keeps the GAME swatch as its 45% term even for the
    # vein ores (whose retint target is the stain) and for the gems (whose
    # retint target is the gem-tinted host): the render-time tint must stay
    # anchored to the game's declared colour
    mean = hex_mean(game_hex) * 0.45 + alb_small.reshape(-1, 3).mean(0) * 255 * 0.55
    roughness_mean = float(np.asarray(Image.open(os.path.join(
        out_b, f"{name}_roughness.png")).convert("L"), np.float32).mean() / 255.0)
    return {"material": name, "family": fam, "anchor": mode,
            "surface_roughness": roughness_mean,
            "technique": technique_of(name), "augment": aug_mode,
            "pbr_channels": channels, "shading": gate,
            "gem_coverage": (float(gem_mask.mean()) if gem_mask is not None
                             else None),
            "mean_rgb": [int(x) for x in mean]}


def export_background(name: str) -> Dict:
    from pprdif.channels import _seam_blend, _wrap_gauss_np
    srcp = os.path.join(DEFAULT, "textures", f"{name}.png")
    d = np.asarray(Image.open(srcp).convert("RGBA")).astype(np.float32)
    alpha = d[..., 3]
    lum_ref = gray(d[..., :3])                                  # float gray
    ap = os.path.join(ANCHORS, f"bg__{name}.png")
    if os.path.exists(ap):
        src = load_rgb(ap)
        mode = "diffusion"
    else:
        src = d[..., :3] / 255.0                                # plumbing only
        mode = "fallback-default-rgb"
    # luminance mapping onto the original background distribution
    cur = gray((src * 255)) / 255.0
    tgt = lum_ref / 255.0
    a = np.array([5, 10, 25, 50, 75, 90, 95], np.float32)
    lut = np.interp(np.linspace(0, 1, 256),
                    np.percentile(cur, a), np.percentile(tgt, a))
    g = lut[np.clip((cur * 255).astype(np.int32), 0, 255)]
    out = np.clip(src * (g / np.maximum(cur, 1e-3))[..., None], 0, 1)
    out = _seam_blend(out, band=24)
    out = _wrap_gauss_np(out, 1.0) * 0.25 + out * 0.75          # soften Grain
    m = Image.fromarray((out * 255).astype(np.uint8)).resize(
        (512, 512), Image.LANCZOS)
    rgba = np.concatenate([np.asarray(m),
                           alpha[..., None].astype(np.uint8)], -1)
    Image.fromarray(rgba).save(os.path.join(PACK, "textures", f"{name}.png"))
    return {"background": name, "anchor": mode}


def gray(rgb: np.ndarray) -> np.ndarray:
    """Luminance in [0,1], robust to float or uint8 input."""
    rgb = np.asarray(rgb, np.float32)
    if rgb.max() > 2.0:
        rgb = rgb / 255.0
    return (0.2126 * rgb[..., 0] + 0.7152 * rgb[..., 1] +
            0.0722 * rgb[..., 2]).clip(0, 1)


def export_showcase(name: str) -> Dict:
    """Presentation props: relight the default pixels (structure-critical)."""
    from pprdif.channels import _seam_blend
    d = np.asarray(Image.open(os.path.join(
        DEFAULT, "textures", f"{name}.png")).convert("RGBA")).astype(np.float32)
    rgb = d[..., :3] / 255.0
    mean = rgb.reshape(-1, 3).mean(0)
    rgb = np.clip(rgb * (0.92 / max(mean.mean(), .05)), 0, 1)
    out = np.concatenate([(_seam_blend(rgb, band=0) * 255).astype(np.uint8),
                          d[..., 3:].astype(np.uint8)], -1)
    Image.fromarray(out).save(os.path.join(PACK, "textures", f"{name}.png"))
    n = Image.open(os.path.join(
        DEFAULT, "textures", f"{name}_normal.png")).convert("RGBA")
    n.save(os.path.join(PACK, "textures", f"{name}_normal.png"))
    return {"showcase": name, "policy": "relit-default"}


# --------------------------------------------------------------------------
def drop_lab_assets(pack: str = None) -> None:
    """Remove the lighting-lab test assets from a cloned pack.

    The lighting lab is a set of TEST-ONLY assets the game session added
    to the default pack (11 materials, 2 textures and a world file). The
    exporter does not synthesise them, so they carry no terrain identity,
    no gem identity and no vein model.

    They must not be REGISTERED either: the engine admits a pack's
    content sources under an aggregate byte limit (102400), and the lab's
    world file plus its descriptors push the cloned manifest over it, so
    the pack stops loading at all. Measured: with the lab entries present
    the stylized pack fails to load with "Content source text exceeds its
    file or aggregate limit"; with them removed it validates with the
    expected fingerprint 6dbee66b47a65ebc.

    The default pack is never touched — the lab assets stay there for the
    game session's own lighting tests.
    """
    pack = pack or PACK
    pt = os.path.join(pack, "pack.toml")
    text = open(pt).read()
    blocks = re.split(r"(?m)(?=^\[)", text)
    kept = []
    dropped = []
    for b in blocks:
        m = re.search(r'^descriptor\s*=\s*"([^"]+)"', b, re.M)
        target = m.group(1) if m else ""
        base = os.path.basename(target)
        if ("lab_" in base) or base.endswith("_lab.toml") \
                or "_lab_" in base or base.startswith("lab_"):
            dropped.append(target)
            continue
        kept.append(b)
    if not dropped:
        return
    open(pt, "w").write("".join(kept))
    for rel in dropped:
        path = os.path.join(pack, rel)
        if os.path.exists(path):
            os.remove(path)
    # the assets the dropped descriptors pointed at
    for rel in ("textures/lab_white.png", "textures/lab_flat_normal.png"):
        path = os.path.join(pack, rel)
        if os.path.exists(path):
            os.remove(path)


# --------------------------------------------------------------------------
def clone_pack_skeleton() -> None:
    """Copy default -> stylized: TOMLs only, then swap pack_id."""
    if os.path.exists(PACK):
        shutil.rmtree(PACK)
    os.makedirs(PACK)
    for d in os.listdir(DEFAULT):
        src = os.path.join(DEFAULT, d)
        if os.path.isdir(src):
            shutil.copytree(src, os.path.join(PACK, d))
    pt = os.path.join(PACK, "pack.toml")
    open(pt, "w").write(open(os.path.join(DEFAULT, "pack.toml")).read().replace(
        'pack_id = "ppr_frontier"', 'pack_id = "ppr.stylized"', 1))
    drop_lab_assets()
    # fresh texture images: delete only the pngs the exporter rewrites
    # (terrain albedo/normal/sidecars + backgrounds + showcase). The pack
    # may also carry test-only assets (e.g. the lighting-lab textures)
    # that have no regenerated counterpart — deleting those would strand
    # the descriptors cloned along with them.
    tex = os.path.join(PACK, "textures")
    sidecars = ("_ao", "_cavity", "_fog", "_height", "_roughness",
                "_transmittance", "_wetness", "_material_id", "_emissive",
                "_opacity")
    regen = {f"{n}{s}.png" for n in FAMILY_OF
             for s in ("", "_normal") + sidecars}
    for f in os.listdir(tex):
        if f.endswith(".png") and (f in regen
                                   or f.startswith(("background", "showcase"))):
            os.remove(os.path.join(tex, f))
    # provenance doc (per-pack convention)
    open(os.path.join(PACK, "PROVENANCE.md"), "w").write(
        "# ppr.stylized — generated asset pack\n\n"
        "Generated by the diffusion tileset pipeline in "
        "`/home/bek/Projects/textures` (`ppr_export_stylized.py`), following "
        "the artistic direction of `PPR_env.png`, `PPR_env2.jpg` and "
        "`PPR_env3.jpg`.\n\n"
        "- Terrain albedo/normal: SDXL-Turbo img2img family anchors "
        "(7 canonical + 4 sheet-3 anchor families: muck, refined_carbon, "
        "rusted_ore, halite) retinted to each material's target colour, "
        "seam-blended, de-lit (low-frequency illumination removed and "
        "luminance detail compressed to base colour; lighting is "
        "reconstructed in realtime from the normal/AO/roughness channels), "
        "downscaled to 256x256. Structural technique variety "
        "is applied pre-tint per material (grit / shatter / flakes / "
        "bubbles / billows / glint; pebble is the base family look) with "
        "per-material "
        "parameters and a toroidal domain warp so no two materials share an "
        "anchor pattern; all wrap-safe.\n"
        "- Wear & tear is procedural-first (deterministic scratches, pits, "
        "dust patina, edge chips per material) and only afterwards a GPU "
        "img2img augmentation pass naturalizes the synthetic layers into "
        "final detail. The pass tries 2 seeds per material and keeps the "
        "highest micro-detail candidate, then restores the authored "
        "luminance percentiles, hue/saturation (small drift budget) and "
        "half of the authored mid/high-frequency relief, so diffusion can "
        "add natural structure without recolouring or flattening the tile. "
        "A stable (name + colour + version) cache key makes --no-gpu "
        "re-exports bit-reproducible. The shipped albedo is then de-lit and "
        "contrast-flattened so it holds no baked illumination; normals and "
        "the other PBR sidecars are still derived from the detailed "
        "pre-flatten source.\n"
        "- Ore/crystal identity pass (post-augment, pre-downscale): iconic "
        "chunky crystal shards are composited into metal ores and crystalline "
        "minerals — uranium and autunite vivid green, copper verdigris + "
        "native copper, iron rust-orange, wolframite cold steel-blue, and "
        "gem-grade flat facet planes with sharp seams for the coloured "
        "crystal family — so materials read at a glance even where that is "
        "less geologically literal. Shard/facet relief feeds the derived "
        "normal/height/AO channels; `_opacity` stays keyed to the pre-overlay "
        "albedo.\n"
        "- backgrounds/: diffusion img2img anchored on the default pack "
        "layers, default alpha stencil preserved.\n"
        "- PBR sidecar channels (not registered in pack.toml — the manifest "
        "is near its 64 KiB cap), 10 per terrain material: "
        "`_ao` / `_cavity` / `_fog` / `_height` / `_roughness` (material TOML "
        "roughness plus a per-material variation profile: gems stay glossy, "
        "metals micro-vary, dry terrain stays matte, wet moss sheens) / "
        "`_transmittance` / `_wetness` (all height-derived from one shared "
        "field, so AO matches the shipped height), `_material_id` (a unique "
        "stable identity colour per material), `_emissive` (color "
        "glow) and `_opacity` — the authored tile border in the "
        "marching-squares top-edge language (interior opaque, four-edge "
        "chunky pebble-modulated hard iso-contour with a ~1 px "
        "anti-aliased transition, per ref_crops "
        "s1/s3_ms_top_edge). Each PNG ships a ready "
        "`asset-texture_.._png.toml` descriptor in the same folder; "
        "register later with two manifest lines each when the engine "
        "learns to consume them.\n"
        "- Authored masonry, refined copper/iron/aluminum and glass preserve "
        "their default source structure, without the rock-variation, wear or "
        "augmentation passes. Pigment tinting preserves manufactured surfaces.\n"
        "- Ore roughness and emission follow the source mineral footprint: "
        "glossy/emissive veins over matte non-emitting host rock. The offline "
        "preview uses GGX/Smith/Schlick reflectance. Runtime scalar roughness "
        "is the map average; regional sidecars remain unregistered.\n"
        "- showcase props: relit default pixels (structure-critical).\n"
        "- All TOML descriptors cloned from the default pack; only "
        "`pack.toml pack_id` and material `[appearance].color_rgba` "
        "(texture means) and `[appearance].roughness` (map averages) were edited.\n\n"
        "Reproduce with `.venv/bin/python ppr_export_stylized.py`.\n")


def opacity_qa(names=("sandstone", "limestone", "basalt", "salt")) -> None:
    """Top-edge QA: albedo composited over the void + the alpha mask, for a
    few representative materials (refreshed on every export)."""
    rows = []
    for n in names:
        alb = load_rgb(os.path.join(PACK, "textures", f"{n}.png"))
        op = np.asarray(Image.open(os.path.join(
            PACK, "textures", f"{n}_opacity.png")).convert("L")
        ).astype(np.float32) / 255.0
        cut = alb * op[..., None] + np.array([0.05, 0.06, 0.11],
                                             np.float32) * (1 - op[..., None])
        strip = np.concatenate([
            cut[:56],
            np.full((56, 3, 3), 1.0, np.float32),
            np.repeat(op[:56][..., None], 3, -1)], 1)
        rows.append(np.concatenate(
            [strip, np.ones((3, strip.shape[1], 3), np.float32)], 0))
    img = np.concatenate(rows, 0)
    img = np.asarray(Image.fromarray(
        (np.clip(img, 0, 1) * 255).astype(np.uint8)).resize(
            (img.shape[1] * 3, img.shape[0] * 3), Image.NEAREST))
    Image.fromarray(img).save(os.path.join(OUT, "qa_opacity_topedge.png"))


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--no-gpu", action="store_true",
                    help="reuse output_stylized/anchors; skip model load")
    ap.add_argument("--seed", type=int, default=11)
    ap.add_argument("--aug-candidates", type=int, default=2,
                    help="GPU augment seeds per material; best-detail wins")
    ap.add_argument("--skip-export", action="store_true")
    args = ap.parse_args()
    t0 = time.time()

    os.makedirs(OUT, exist_ok=True)
    if not args.skip_export:
        clone_pack_skeleton()
    if not args.no_gpu:
        build_anchors(args.seed)
    sampler = None
    if not args.no_gpu:
        sampler = _Sampler(load_ctx(), seamless=True)

    if args.skip_export:
        return
    mats_dir = os.path.join(DEFAULT, "materials")
    report = {"materials": [], "backgrounds": [], "showcase": [],
              "runtime_sec": 0}
    for f in sorted(os.listdir(mats_dir)):
        if not f.startswith("asset-material_"):
            continue
        name = f[len("asset-material_"):-len(".toml")]
        if name.startswith("showcase_"):
            continue
        if name not in FAMILY_OF:
            # The game session may drop test-only materials into the
            # default pack (e.g. the lighting-lab assets): the exporter
            # synthesises terrain only, so leave their cloned
            # descriptors/textures untouched instead of KeyError-ing.
            continue
        info = export_material(name, os.path.join(mats_dir, f),
                               sampler=sampler,
                               aug_candidates=args.aug_candidates)
        report["materials"].append(info)
    del sampler
    write_shading_report()
    for f in sorted(os.listdir(os.path.join(DEFAULT, "textures"))):
        base, ext = os.path.splitext(f)
        if ext != ".png" or "_normal" in base:
            continue
        if base.startswith("background"):
            report["backgrounds"].append(export_background(base))
        elif base.startswith("showcase"):
            report["showcase"].append(export_showcase(base))
    # missing showcase normal? default has them; ensured above.

    # rewrite material color_rgba from generated texture means
    for info in report["materials"]:
        p = os.path.join(PACK, "materials", f"asset-material_{info['material']}.toml")
        t = open(p).read()
        r, g, b = info["mean_rgb"]
        rgba = f"{r:02X}{g:02X}{b:02X}FF"
        # The runtime currently reads a scalar roughness. Keep it in sync
        # with the regional sidecar's average while preserving the full map
        # for consumers (including the preview) that support regional gloss.
        # The gems are the exception: their map is bimodal (a polished
        # crystal in a matte rock), so its MEAN describes neither, and the
        # engine would ship a diamond as rough. The game's own declared
        # roughness stands for them.
        if info["material"] not in GEM_SET:
            t = re.sub(r"(?m)^roughness = [0-9.]+$",
                       f"roughness = {info['surface_roughness']:.4f}", t,
                       count=1)
        if "color_rgba" in t:
            t = re.sub(r'color_rgba = "[0-9A-F]{8}"',
                       lambda m: f'color_rgba = "{rgba}"', t, count=1)
            open(p, "w").write(t)

    # QA strip
    names = [i["material"] for i in report["materials"]]
    tiles = []
    for n in names:
        im = Image.open(os.path.join(PACK, "textures", f"{n}.png"))
        tiles.append(np.asarray(im.convert("RGB")))
    rows = [np.hstack(tiles[i:i + 10])
            for i in range(0, len(tiles), 10) if tiles[i:i + 10]]
    width = max(r.shape[1] for r in rows)
    rows = [np.pad(r, ((0, 0), (0, width - r.shape[1]), (0, 0)), constant_values=32)
            for r in rows]
    Image.fromarray(np.vstack(rows)).save(os.path.join(OUT, "qa_sheet.png"))

    # PBR sidecar QA: all 10 sidecar channels per sampled material row
    sample = [n for n in
              ["sandstone", "clay", "crystal", "water", "magma", "iron_ore",
               "salt", "snow"]
              if n in names]
    sidecars = ["_ao", "_cavity", "_fog", "_height", "_roughness",
                "_transmittance", "_wetness", "_material_id", "_emissive",
                "_opacity"]
    chans = []
    for n in sample:
        strip = np.hstack([
            np.asarray(Image.open(os.path.join(
                PACK, "textures", f"{n}{s}.png")).convert("RGB"))
            for s in sidecars])
        label = np.full((36, strip.shape[1], 3), 24, np.uint8)
        chans.append(label)
        chans.append(strip)
    Image.fromarray(np.vstack(chans)).save(os.path.join(OUT, "qa_channels.png"))
    opacity_qa()

    report["counts"] = {"materials": len(names),
                        "backgrounds": len(report["backgrounds"]),
                        "showcase": len(report["showcase"]),
                        "pbr_channels": len(names) * 10}
    report["runtime_sec"] = round(time.time() - t0, 1)
    json.dump(report, open(os.path.join(OUT, "manifest.json"), "w"), indent=2)
    print(f"stylized pack ready: {PACK} ({report['counts']}) in "
          f"{report['runtime_sec']}s — validate with app.game "
          f"--validate-worldgen --worldgen-root={PACK}")


if __name__ == "__main__":
    main()
