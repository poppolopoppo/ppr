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


def _integer_cycles(cycles: float) -> int:
    """Nearest whole number of wave periods across one tile, at least one."""
    return max(1, int(round(cycles)))


def _tonal_wave(driver: np.ndarray, size: int, cycles: int,
                phase: float, *, cosine: bool = False) -> np.ndarray:
    """Sine (or cosine) of `cycles` whole periods across the tile.

    `cycles` must be an integer: only then does the wave — and every field it
    drives — repeat after `size`, so the displacement stays inside the torus
    instead of leaving a hard join at the wrap cut.
    """
    wave = np.cos if cosine else np.sin
    return wave(2.0 * np.pi * cycles * driver / size + phase)


def _warp_axis(base: np.ndarray, driver: np.ndarray, size: int,
               amplitude: float, cycles: int, phase: float,
               *, cosine: bool = False) -> np.ndarray:
    """Displace `base` by a whole-cycle wave of the *other* axis.

    Keeping the axis being moved separate from the coordinate that drives the
    displacement preserves the cross-axis bend: x bends as a function of y and
    y as a function of x. Driving the base axis with itself would turn the
    bend into an axis-aligned squeeze.
    """
    offset = amplitude * _tonal_wave(driver, size, cycles, phase,
                                     cosine=cosine)
    return (base + offset) % size


def _integer_wavevector(angle: float, cycles: int) -> tuple[int, int]:
    """Nearest integer wavevector for a plane wave travelling at `angle`.

    Both components are whole cycles per tile, so the plane wave repeats
    after one tile; rounding each component keeps the direction and the
    spatial frequency within half a cycle of the continuous draw.
    """
    return (int(round(cycles * np.cos(angle))),
            int(round(cycles * np.sin(angle))))


def _striation(xx: np.ndarray, yy: np.ndarray, size: int,
               kx: int, ky: int, phase: float) -> np.ndarray:
    """Plane wave with an integer wavevector; periodic on the tile."""
    return 0.5 + 0.5 * np.sin(
        2.0 * np.pi * (kx * xx + ky * yy) / size + phase)


def _toroidal_site_distance(p: np.ndarray, sites: np.ndarray,
                            size: int, stretch: float = 1.0, *, square: bool = False) -> np.ndarray:
    """Distance from grid points p (HxWxy float) to sites (HxWx2), wrap-aware.

    The shortest toroidal displacement is taken first and the anisotropic
    scale is applied afterwards: stretching the absolute coordinates (or the
    sites) would wrap at the stretched period and describe a different,
    non-repeating metric.
    """
    d = p - sites
    d = d - size * np.round(d / size)
    scaled = d.copy()
    scaled[..., 1] *= stretch
    if square:
        return np.max(np.abs(scaled), axis=-1)
    return np.sqrt(scaled[..., 0] ** 2 + scaled[..., 1] ** 2)


def _voronoi_sites(size: int, rng: np.random.Generator, cells: int
                   ) -> Tuple[np.ndarray, np.ndarray]:
    """Jittered one-site-per-cell layout, positions in tile pixels."""
    jit = rng.random((cells, cells, 2)).astype(np.float32)
    cell_w = size / cells
    site_of_cell = ((np.stack(np.meshgrid(np.arange(cells),
                                          np.arange(cells), indexing="ij"),
                              -1) + jit) * cell_w).astype(np.float32)
    cell_val = rng.random((cells, cells)).astype(np.float32)
    return site_of_cell, cell_val


def _candidate_radius(stretch: float) -> int:
    """Cell offsets that can hold a nearest or second-nearest site.

    A query in the middle of its cell is at most `cw * sqrt(1 + s^2)` from
    that cell's site (s = y stretch), while a site `k` cells away is at least
    `min(1, s) * (k - 1) * cw` away in the stretched metric. Any site beyond
    that inside the nearest distance cannot be nearest, so the search radius
    is the smallest k that covers the bound: two rings for s = 1 and three for
    the largest supported stretch (2.5). A fixed one-ring window truncates the
    nearest and second-nearest candidates under stretch, and that truncation
    changes across the wrap cut.
    """
    reach = float(np.sqrt(1.0 + stretch * stretch)) / min(1.0, stretch)
    return int(np.ceil(reach))


def _voronoi_fields(size: int, rng: np.random.Generator, cells: int,
                    stretch: float = 1.0, *, distance: bool = False,
                    square: bool = False) -> Tuple[np.ndarray, np.ndarray]:
    """Periodic jittered-grid Voronoi: (d2-d1) crack band + per-cell value."""
    coords = np.stack(np.meshgrid(np.arange(size), np.arange(size),
                                  indexing="ij"), -1).astype(np.float32)
    cell_w = size / cells
    site_of_cell, cell_val = _voronoi_sites(size, rng, cells)
    ci = np.clip((coords[..., 0] // cell_w).astype(int) % cells, 0, cells - 1)
    cj = np.clip((coords[..., 1] // cell_w).astype(int) % cells, 0, cells - 1)
    radius = _candidate_radius(stretch)
    # A window wider than the grid revisits cells; enumerate each physical
    # cell once, or the nearest-two are the same site twice (d2 - d1 == 0).
    steps = sorted({offset % cells for offset in range(-radius, radius + 1)})
    offsets = [(di, dj) for di in steps for dj in steps]
    d_all = np.full((size, size, len(offsets)), 1e9, np.float32)
    val_all = np.zeros((size, size, len(offsets)), np.float32)
    for k, (di, dj) in enumerate(offsets):
        sn = site_of_cell[(ci + di) % cells, (cj + dj) % cells]
        vn = cell_val[(ci + di) % cells, (cj + dj) % cells]
        d_all[..., k] = _toroidal_site_distance(coords, sn, size, stretch, square=square)
        val_all[..., k] = vn
    two = np.partition(d_all, 1, axis=-1)[..., :2]
    nearest = np.argmin(d_all, axis=-1)[..., None]
    v1 = np.take_along_axis(val_all, nearest, -1)[..., 0]
    field = two[..., 0] if distance else two[..., 1] - two[..., 0]
    return field, v1


_PIGMENT_STRENGTH = {
    "coal": 0.72, "gneiss": 0.72, "pumice": 1.02, "dolomite": 0.65,
    "salt": 0.82, "snow": 0.32, "ice": 0.28,
}
PIGMENT_VALUE_FLOORS = {"coal": 0.41, "salt": 0.70, "snow": 0.85, "ice": 0.66}


def material_pigment(name: str, size: int) -> np.ndarray | None:
    """Broad mineral structure that is pigment rather than baked illumination."""
    if name not in _PIGMENT_STRENGTH:
        return None

    from pprlib.core import fbm, smoothstep

    rng = np.random.default_rng(h32("pigment-" + name))
    y, x = np.mgrid[:size, :size].astype(np.float32) / size
    phase = 2 * np.pi * float(rng.random())
    fold = np.sin(2 * np.pi * x + phase)

    if name == "gneiss":
        irregular = fbm(size, rng, 3, 2) - 0.5
        rock = 4 * (y + 0.10 * fold + 0.055 * irregular) + 0.17 * np.sin(4 * np.pi * x + phase / 2)
        broad = 0.5 + 0.5 * np.cos(2 * np.pi * rock)
        laminae = 0.5 + 0.5 * np.cos(4 * np.pi * rock + 0.8)
        value = 0.80 * broad + 0.16 * laminae + 0.10 * irregular
    elif name == "coal":
        # Two uneven sets of dull cleat faces catch a little neutral light.
        cleats = np.sin(2 * np.pi * (3 * y + x + 0.075 * fold))
        value = 0.55 * smoothstep(-0.55, 0.65, cleats) + 0.45 * fbm(size, rng, 6, 2)
    elif name == "ice":
        # Long continuous sheets rather than grains or closed cells.
        sheet = np.sin(2 * np.pi * (x + 0.14 * np.sin(2 * np.pi * y + phase)))
        value = 0.6 + 0.24 * sheet - 0.20 * np.exp(-np.square((sheet + 0.15) / 0.17))
    else:
        cells = {"pumice": 6, "dolomite": 4, "salt": 4, "snow": 4}[name]
        distance, tone = _voronoi_fields(size, rng, cells, distance=True, square=name == "salt")
        distance *= cells / size
        if name == "pumice":
            radius = 0.16 + 0.27 * tone
            value = smoothstep(0.70, 1.18, distance / radius)
        elif name == "salt":
            outer = 0.30 + 0.16 * tone
            face = 1.0 - smoothstep(0.78, 1.0, distance / outer)
            value = 0.20 + (0.50 + 0.30 * tone) * face
        elif name == "snow":
            # Broad soft aggregates. Avoid high-frequency crystal glint.
            dome = np.exp(-np.square(distance / 0.42))
            value = 0.68 * dome + 0.32 * fbm(size, rng, 3, 2)
        else:
            rounded = np.exp(-np.square(distance / 0.48))
            value = 0.25 + (0.44 + 0.24 * tone) * rounded

    return (1.0 + _PIGMENT_STRENGTH[name] * (value - value.mean())).astype(np.float32)


def vary_structure(src: np.ndarray, name: str, *, pigment: np.ndarray | None = None) -> np.ndarray:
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
    # toroidal domain warp: every material gets its own mild phase and a
    # whole number of wave cycles per tile so family-mates that hit the same
    # anchor variant still diverge without leaving a join at the wrap cut
    import cv2 as _cv
    S = src.shape[0]
    yy, xx = np.mgrid[0:S, 0:S].astype(np.float32)
    A1, A2 = float(rng.uniform(5, 14)), float(rng.uniform(5, 14))
    f1 = _integer_cycles(float(rng.uniform(1.2, 2.8)))
    f2 = _integer_cycles(float(rng.uniform(1.2, 2.8)))
    p1, p2 = float(rng.uniform(0, 6.3)), float(rng.uniform(0, 6.3))
    mx = _warp_axis(xx, yy, S, A1, f1, p1)
    my = _warp_axis(yy, xx, S, A2, f2, p2)
    src = _cv.remap((np.clip(src, 0, 1) * 255).astype(np.uint8), mx, my,
                    _cv.INTER_LINEAR, borderMode=_cv.BORDER_WRAP
                    ).astype(np.float32) / 255.0
    if pigment is not None:
        sigma = {"ice": 11.0, "snow": 8.0, "salt": 5.0}.get(name, 2.2)
        softened = 0.85 * _wrap_gauss_np(src, sigma) + 0.15 * src
        return np.clip(softened * pigment[..., None], 0, 1)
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
        fr = _integer_cycles(float(rng.uniform(1.2, 2.8)))
        ph = float(rng.uniform(0, 2 * np.pi))
        wx = _warp_axis(xx, yy, size, A, fr, ph)
        wy = _warp_axis(yy, xx, size, A, fr, -ph, cosine=True)
        b = _cv.remap(b.astype(np.float32), wx, wy, _cv.INTER_LINEAR,
                      borderMode=_cv.BORDER_WRAP)
        th = float(rng.uniform(0, np.pi))
        cycles = _integer_cycles(float(rng.uniform(9, 20)))
        kx, ky = _integer_wavevector(th, cycles)
        stri = _striation(xx, yy, size, kx, ky,
                          float(rng.uniform(0, 2 * np.pi)))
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
