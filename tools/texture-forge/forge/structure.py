"""Material families and periodic structure recipes."""

from __future__ import annotations

import hashlib
from typing import Dict

import numpy as np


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
    from forge.diffusion.channels import _lum, _wrap_gauss_np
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
