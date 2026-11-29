"""
pprlib.core
===========
Procedural material forge for the PPR terrain tileset.

Everything is generated from palettes sampled off the two reference sheets and
rendered with a physically-inspired but deliberately stylised bake:
rounded pebble/cobble beds -> baked albedo + normal + height + AO + roughness,
with emissive/wetness/fog/transmittance masks for the radiance-cascade passes.
"""
from __future__ import annotations

from dataclasses import dataclass, field
from typing import Dict, List, Tuple

import cv2
import numpy as np

# --------------------------------------------------------------------------
# Palette extracted from the "PALETTE (from in-game)" panels + sheet swatches
# --------------------------------------------------------------------------
PALETTES: Dict[str, List[str]] = {
    # deep-shadow -> dark -> mid -> light -> cream highlight
    "sediment": ["#2A1B14", "#6B3A24", "#9A5530", "#C07C4C", "#D9A06B", "#E2B383", "#EFD3A9"],
    "clay":     ["#1D1C23", "#68301F", "#A84426", "#D66A2C", "#EE8438", "#F0A354", "#EFC993"],
    "dark_rock": ["#0B0910", "#1D1B26", "#302E3A", "#474351", "#665F70", "#948A9A", "#CFC9CF"],
    "metal_ore": ["#161320", "#2C2739", "#453D55", "#615472", "#887792", "#B4A7B6", "#DED5DD"],
    "crystal":  ["#0D0817", "#261339", "#40205F", "#5C2C8A", "#8138C8", "#B24CF2", "#E9A8FF"],
    "cavern":   ["#0E141D", "#182231", "#253244", "#354250", "#4C5760", "#71797C"],
    "water":    ["#051A38", "#073563", "#0A5AA0", "#0784D6", "#22B9F2", "#7FE9FF", "#E8FDFF"],
}

PALETTE_RGB: Dict[str, np.ndarray] = {
    k: np.array([[int(c[i:i + 2], 16) for i in (1, 3, 5)] for c in v],
                dtype=np.float32) / 255.0
    for k, v in PALETTES.items()
}

MATERIAL_IDS: Dict[str, Tuple[int, int, int]] = {
    "sediment": (201, 162, 39),
    "clay": (192, 90, 42),
    "dark_rock": (58, 58, 74),
    "metal_ore": (122, 106, 150),
    "crystal": (176, 60, 232),
    "cavern": (51, 70, 63),
    "water": (30, 155, 224),
}


# --------------------------------------------------------------------------
# Seamless noise helpers
# --------------------------------------------------------------------------
def periodic_value_noise(size: int, cells: int, rng: np.random.Generator) -> np.ndarray:
    """Bilinear value noise that wraps exactly at `size`."""
    grid = rng.random((cells, cells), dtype=np.float32)
    u = (np.arange(size, dtype=np.float32) + 0.5) * (cells / size)
    x0 = np.floor(u).astype(np.int32)
    fx = u - x0
    fx = fx * fx * (3.0 - 2.0 * fx)
    y0, fy = x0, fx
    x0m, x1m = x0 % cells, (x0 + 1) % cells
    y0m, y1m = y0 % cells, (y0 + 1) % cells

    n00 = grid[np.ix_(y0m, x0m)]
    n10 = grid[np.ix_(y0m, x1m)]
    n01 = grid[np.ix_(y1m, x0m)]
    n11 = grid[np.ix_(y1m, x1m)]
    a = n00 + (n10 - n00) * fx[None, :]
    b = n01 + (n11 - n01) * fx[None, :]
    return a + (b - a) * fy[:, None]


def fbm(size: int, rng: np.random.Generator, base_cells: int = 4,
        octaves: int = 5, persistence: float = 0.5) -> np.ndarray:
    out = np.zeros((size, size), np.float32)
    amp, total, cells = 1.0, 0.0, base_cells
    for _ in range(octaves):
        out += amp * periodic_value_noise(size, cells, rng)
        total += amp
        amp *= persistence
        cells *= 2
    return out / total


def fbm_at(size: int, rng: np.random.Generator, base_cells: int = 4,
           octaves: int = 5) -> np.ndarray:
    return fbm(size, rng, base_cells, octaves)


def wrap_blur(img: np.ndarray, radius: int) -> np.ndarray:
    if radius <= 0:
        return img
    k = radius * 2 + 1
    pad = k * 3
    if img.ndim == 2:
        p = np.pad(img, pad, mode="wrap")
    else:
        p = np.pad(img, ((pad, pad), (pad, pad), (0, 0)), mode="wrap")
    b = cv2.GaussianBlur(p, (k, k), 0, borderType=cv2.BORDER_REFLECT)
    return b[pad:-pad, pad:-pad]


def wrap_gauss(img: np.ndarray, sigma: float) -> np.ndarray:
    """Gaussian blur that stays seamless at the tile border."""
    if sigma <= 0:
        return img
    k = max(1, int(3 * sigma))
    h, w = img.shape[:2]
    pad = cv2.copyMakeBorder(img, k, k, k, k, cv2.BORDER_WRAP)
    out = cv2.GaussianBlur(pad, (0, 0), sigma)
    return out[k:k + h, k:k + w]


def smoothstep(e0, e1, x):
    denom = np.asarray(e1 - e0, dtype=np.float32)
    denom = np.where(np.abs(denom) < 1e-6, 1e-6, denom)
    t = np.clip((x - e0) / denom, 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def sky_illumination(xx: np.ndarray, yy: np.ndarray, *,
                     wave: Tuple[int, int] = (1, 1),
                     phase: float = 0.9) -> np.ndarray:
    """Large-scale illumination band that repeats after one tile.

    `xx`/`yy` are tile coordinates in [0, 1). Both wavevector components are
    whole cycles per tile, so the band wraps without a diagonal seam; a
    fractional component leaves a hard join wherever the tile repeats.
    """
    return 0.5 + 0.5 * np.sin(
        2.0 * np.pi * (wave[0] * xx + wave[1] * yy) + phase)


def sobel_wrap(H: np.ndarray) -> Tuple[np.ndarray, np.ndarray]:
    """3x3 Sobel with toroidal borders (cv2 rejects BORDER_WRAP here)."""
    Hm = np.roll(H, 1, axis=1)
    Hp = np.roll(H, -1, axis=1)
    Htm = np.roll(np.roll(H, 1, axis=0), 1, axis=1)
    Htp = np.roll(np.roll(H, 1, axis=0), -1, axis=1)
    Hbm = np.roll(np.roll(H, -1, axis=0), 1, axis=1)
    Hbp = np.roll(np.roll(H, -1, axis=0), -1, axis=1)
    gx = ((Htp - Htm) + 2.0 * (Hp - Hm) + (Hbp - Hbm)) / 8.0

    Ht = np.roll(H, 1, axis=0)
    Hb = np.roll(H, -1, axis=0)
    Hlt = np.roll(np.roll(H, 1, axis=0), 1, axis=1)
    Hrt = np.roll(np.roll(H, 1, axis=0), -1, axis=1)
    Hlb = np.roll(np.roll(H, -1, axis=0), 1, axis=1)
    Hrb = np.roll(np.roll(H, -1, axis=0), -1, axis=1)
    gy = ((Hlb - Hlt) + 2.0 * (Hb - Ht) + (Hrb - Hrt)) / 8.0
    return gx.astype(np.float32), gy.astype(np.float32)


def lerp(a, b, t):
    return a + (b - a) * t


def rgb(hexstr: str) -> np.ndarray:
    return np.array([int(hexstr[i:i + 2], 16) for i in (1, 3, 5)],
                    np.float32) / 255.0


# --------------------------------------------------------------------------
# Material recipe
# --------------------------------------------------------------------------
@dataclass
class PebbleClass:
    count: int
    rmin: float          # fraction of texture size
    rmax: float
    aspect: Tuple[float, float] = (0.62, 1.0)
    exponent: Tuple[float, float] = (1.9, 3.0)
    flat: float = 0.55   # 0 = dome, 1 = flat top
    thickness: float = 0.36  # * radius
    color_bias: float = 0.0  # 0 = matrix-side, 1 = cream-side


@dataclass
class MaterialSpec:
    name: str
    palette: str
    medium: str                       # pebble | water | cavern
    classes: List[PebbleClass]
    matrix_idx: int = 1
    ambient: float = 0.34
    diffuse: float = 0.78
    specular: float = 0.28
    shininess: float = 26.0
    normal_strength: float = 5.0
    roughness_base: float = 0.72
    roughness_var: float = 0.20
    emissive: str = "none"            # none | ore | crystal | water
    accent: str = "#7FE4FF"
    rim_color: str = "#FFD9A0"
    rim_gain: float = 0.16
    crack_gain: float = 0.55
    strata: float = 0.0
    gravel_gain: float = 1.0
    detail_gain: float = 1.0
    wet_mask: bool = False
    fog_gain: float = 0.30
    transmittance_gain: float = 0.02
    exposure: float = 1.0
    extra: Dict = field(default_factory=dict)


MATERIAL_SPECS: Dict[str, MaterialSpec] = {
    "sediment": MaterialSpec(
        "sediment", "sediment", "pebble",
        classes=[
            PebbleClass(22, .075, .125, (0.72, 1.0), (2.0, 2.7), 0.35, 0.28, 0.15),
            PebbleClass(58, .042, .075, (0.70, 1.0), (2.0, 2.9), 0.38, 0.30, 0.35),
            PebbleClass(150, .022, .042, (0.74, 1.0), (1.9, 2.6), 0.42, 0.33, 0.60),
            PebbleClass(280, .010, .022, (0.78, 1.0), (1.9, 2.5), 0.45, 0.32, 0.55),
        ],
        matrix_idx=1, ambient=.38, diffuse=.84, specular=.13, shininess=18,
        normal_strength=4.6, roughness_base=.74, crack_gain=.62,
        strata=.55, wet_mask=True, fog_gain=.34, rim_color="#FFD9A8", rim_gain=.10,
        exposure=1.30,
        transmittance_gain=.05,
    ),
    "clay": MaterialSpec(
        "clay", "clay", "pebble",
        classes=[
            PebbleClass(26, .065, .105, (0.72, 1.0), (2.0, 2.8), 0.32, 0.30, 0.2),
            PebbleClass(70, .035, .062, (0.70, 1.0), (1.9, 2.8), 0.36, 0.33, 0.45),
            PebbleClass(170, .018, .034, (0.74, 1.0), (1.9, 2.6), 0.40, 0.34, 0.70),
            PebbleClass(250, .008, .017, (0.78, 1.0), (1.9, 2.5), 0.45, 0.33, 0.6),
        ],
        matrix_idx=1, ambient=.36, diffuse=.88, specular=.11, shininess=14,
        normal_strength=5.2, roughness_base=.70, crack_gain=.55,
        strata=.30, wet_mask=True, fog_gain=.28, rim_color="#FFC266", exposure=1.24,
    ),
    "dark_rock": MaterialSpec(
        "dark_rock", "dark_rock", "pebble",
        classes=[
            PebbleClass(34, .070, .125, (0.60, 0.98), (2.6, 3.6), 0.62, 0.22, 0.2),
            PebbleClass(90, .034, .065, (0.60, 0.98), (2.4, 3.6), 0.60, 0.26, 0.45),
            PebbleClass(180, .016, .034, (0.65, 1.0), (2.2, 3.2), 0.56, 0.28, 0.7),
        ],
        matrix_idx=1, ambient=.26, diffuse=.62, specular=.36, shininess=42,
        normal_strength=6.5, roughness_base=.42, roughness_var=.22,
        crack_gain=.45, fog_gain=.22, rim_color="#9FBCFF", rim_gain=.18, exposure=1.02,
        transmittance_gain=.02,
    ),
    "metal_ore": MaterialSpec(
        "metal_ore", "metal_ore", "pebble",
        classes=[
            PebbleClass(34, .065, .115, (0.62, 1.0), (2.2, 3.2), 0.55, 0.26, 0.15),
            PebbleClass(90, .032, .060, (0.62, 1.0), (2.1, 3.0), 0.52, 0.30, 0.4),
            PebbleClass(180, .015, .030, (0.68, 1.0), (2.0, 2.8), 0.50, 0.32, 0.65),
        ],
        matrix_idx=1, ambient=.29, diffuse=.62, specular=.30, shininess=22,
        normal_strength=5.6, roughness_base=.48, roughness_var=.20,
        emissive="ore", accent="#8FE8FF", crack_gain=.45, fog_gain=.20,
        rim_color="#B7D8FF", rim_gain=.16, transmittance_gain=.02, exposure=1.30,
    ),
    "crystal": MaterialSpec(
        "crystal", "crystal", "pebble",
        classes=[
            PebbleClass(30, .055, .095, (0.62, 1.0), (2.1, 3.0), 0.48, 0.26, 0.15),
            PebbleClass(80, .028, .052, (0.64, 1.0), (2.0, 3.0), 0.48, 0.30, 0.4),
            PebbleClass(170, .013, .028, (0.68, 1.0), (1.9, 2.7), 0.50, 0.32, 0.7),
        ],
        matrix_idx=1, ambient=.27, diffuse=.58, specular=.46, shininess=44,
        normal_strength=6.0, roughness_base=.40, roughness_var=.20,
        emissive="crystal", accent="#74F4FF", crack_gain=.42, fog_gain=.20,
        rim_color="#FF7BF0", rim_gain=.24, transmittance_gain=.12, exposure=1.28,
    ),
    "cavern": MaterialSpec(
        "cavern", "cavern", "cavern", classes=[],
        matrix_idx=2, ambient=.30, diffuse=.55, specular=.10,
        normal_strength=2.0, roughness_base=.88, roughness_var=.08,
        fog_gain=.72, transmittance_gain=.0, exposure=1.2,
    ),
    "water": MaterialSpec(
        "water", "water", "water", classes=[],
        matrix_idx=2, ambient=.32, diffuse=.55, specular=.30,
        normal_strength=2.8, roughness_base=.12, roughness_var=.08,
        emissive="water", accent="#A9F6FF", fog_gain=.22, exposure=1.22,
        transmittance_gain=.95,
    ),
}


# --------------------------------------------------------------------------
# Pebble stamping
# --------------------------------------------------------------------------
def _pebble_field(size: int, rng: np.random.Generator, spec: MaterialSpec,
                  p: Dict) -> Tuple[np.ndarray, np.ndarray, np.ndarray,
                                    np.ndarray, np.ndarray]:
    """Returns height (px), id map, per-id colour index, per-id tint, mask."""
    H = (0.8 + 5.0 * fbm(size, rng, 4, 4)).astype(np.float32)

    # sediment strata: gentle horizontal beds
    if spec.strata > 0:
        yy = np.arange(size, dtype=np.float32)[:, None] / size
        warp = fbm(size, rng, 3, 3) - 0.5
        bands = np.sin((yy * 7.0 + warp * 1.6) * np.pi * 2.0)
        H += (bands * spec.strata * 2.2).astype(np.float32)
        H = np.maximum(H, 0.2)

    ID = np.full((size, size), -1, np.int32)
    tints = [1.0]
    colours = [0]
    mask = np.zeros((size, size), np.float32)

    pebbles = []
    for ci, klass in enumerate(spec.classes):
        count = max(2, int(round(klass.count * p.get("gravel", 1.0)
                                 if ci >= 2 else klass.count)))
        rmin, rmax = klass.rmin * size, klass.rmax * size
        # jittered stratified centres
        cols = int(np.ceil(np.sqrt(count)))
        rows = int(np.ceil(count / cols))
        cell_w, cell_h = size / cols, size / rows
        for r in range(rows):
            for c in range(cols):
                if rng.random() < 0.06:
                    continue
                cx = (c + 0.5 + rng.uniform(-0.42, 0.42)) * cell_w
                cy = (r + 0.5 + rng.uniform(-0.42, 0.42)) * cell_h
                rad = rng.uniform(rmin, rmax) * p.get("scale", 1.0)
                pebbles.append((ci, cx % size, cy % size, rad))

    # shuffle within class, then draw big -> small so gravel sits on top
    pebbles.sort(key=lambda q: -q[3])

    pal = PALETTE_RGB[spec.palette]
    ncol = len(pal)
    for idx, (ci, cx, cy, rad) in enumerate(pebbles):
        klass = spec.classes[ci]
        aspect = rng.uniform(*klass.aspect)
        a = rad
        b = rad * aspect
        rot = rng.uniform(0, np.pi)
        ex = rng.uniform(*klass.exponent)
        thick = rad * klass.thickness * rng.uniform(0.8, 1.25)
        chip = rng.uniform(0.02, 0.065)
        chip_f = rng.integers(2, 5)
        chip_p = rng.uniform(0, 6.28)
        tilt = rng.uniform(-0.35, 0.35)

        R = int(np.ceil(max(a, b) * 1.16)) + 2
        yy = np.arange(cy - R, cy + R + 1, dtype=np.float32)
        xx = np.arange(cx - R, cx + R + 1, dtype=np.float32)
        ly = yy[:, None] - cy
        lx = xx[None, :] - cx
        ca, sa = np.cos(rot), np.sin(rot)
        xr = lx * ca + ly * sa
        yr = -lx * sa + ly * ca
        xr = xr * (1.0 + tilt * yr / max(b, 1.0))
        q = (np.abs(xr / a) ** ex + np.abs(yr / b) ** ex) ** (1.0 / ex)
        th = np.arctan2(yr, xr)
        q = q * (1.0 + chip * np.sin(chip_f * th + chip_p))
        inside = q < 1.0
        if not inside.any():
            continue

        qq = np.clip(q, 0.0, 1.0)
        dome = np.cos(qq * (np.pi * 0.5)) ** (0.72 + 0.55 * klass.flat)
        dome = dome * np.clip((1.0 - qq) * 6.0, 0.0, 1.0)
        gy, gx = cy % size, cx % size
        foundation = float(H[int(gy), int(gx)])
        surf = foundation * 0.82 + thick * dome
        surf = np.where(inside, surf, -1.0)

        # colour index: large stones darker, gravel paler (ref sheets)
        shade = 1.0 - ci / max(len(spec.classes) - 1, 1)
        cidx = int(np.clip(round(4.5 - 1.5 * shade + rng.normal(0, 0.65)
                                 + klass.color_bias * 0.5), 1, ncol - 1))
        tint = float(np.clip(rng.normal(1.0, 0.075), 0.78, 1.22))

        iy = np.arange(cy - R, cy + R + 1, dtype=np.int64) % size
        ix = np.arange(cx - R, cx + R + 1, dtype=np.int64) % size
        yy_i, xx_i = np.ix_(iy, ix)
        hsub = H[yy_i, xx_i]
        better = surf > hsub
        H[yy_i, xx_i] = np.where(better, surf, hsub)

        # register pebble id (0 is matrix)
        PID = len(tints)
        ID[yy_i, xx_i] = np.where(better, PID, ID[yy_i, xx_i])
        tints.append(tint)
        colours.append(cidx)
        mask[yy_i, xx_i] = np.where(better, 1.0, mask[yy_i, xx_i])

    tints = np.array(tints, np.float32)
    colours = np.array(colours, np.int32)
    return H, ID, colours, tints, mask


def _bed_lighting(H: np.ndarray, spec: MaterialSpec, p: Dict,
                  rng: np.random.Generator, ID=None
                  ) -> Tuple[np.ndarray, np.ndarray, np.ndarray, np.ndarray,
                             np.ndarray, np.ndarray]:
    """Normal, AO, cast shadow, specular, rim and crack masks from height."""
    s = spec.normal_strength * p.get("bake", 1.0)
    gx, gy = sobel_wrap(H)
    gx = gx * (s / 4.0)
    gy = gy * (s / 4.0)
    nz = np.ones_like(gx)
    N = np.stack([-gx, -gy, nz], axis=-1)
    N /= np.linalg.norm(N, axis=-1, keepdims=True) + 1e-6

    L = np.array([-0.46, -0.64, 0.62], np.float32)
    L /= np.linalg.norm(L)
    V = np.array([0.0, 0.0, 1.0], np.float32)
    Hv = L + V
    Hv /= np.linalg.norm(Hv)
    diff = np.clip(N @ L, 0.0, 1.0)
    specmask = np.clip(N @ Hv, 0.0, 1.0) ** spec.shininess

    # cast shadow: sample height towards the light, occlude if taller
    sy, sx = -3, -3
    Hs = np.roll(H, shift=(sy, sx), axis=(0, 1))
    occ = np.clip((Hs - H) * 0.30, 0.0, 0.55)
    occ = wrap_blur(occ, 3)

    ao = np.ones_like(H)
    # multi-scale cavity occlusion: local contact shadow + broad crevice + pans
    for r, k in ((2, 0.34), (7, 0.17), (21, 0.048)):
        cavity = np.clip((wrap_blur(H, r) - H) * k, 0.0, 0.72)
        ao *= 1.0 - cavity
    ao = np.clip(ao * (1.0 - occ * 0.62), 0.05, 1.0)

    # pebble crack network (id discontinuities)
    if ID is not None:
        hard = np.zeros_like(H)
        for dy, dx in ((1, 0), (-1, 0), (0, 1), (0, -1)):
            hard = np.maximum(hard, (np.roll(ID, (dy, dx), (0, 1)) != ID)
                              .astype(np.float32))
        crack = wrap_blur(hard, 1)
        crack = np.clip(crack * 2.4 * spec.crack_gain, 0.0, 1.0)
    else:
        crack = np.zeros_like(H)
    # cracks sit in the deepest part of the cavity, so they occlude too
    ao = np.clip(ao * (1.0 - crack * 0.42), 0.05, 1.0)
    # broad height term: pan/valley occlusion reads at low frequency, keeping
    # AO physically tied to the blurred height field instead of only to
    # high-frequency cavity noise
    hb = wrap_blur(H, 9)
    hn = (hb - float(hb.min())) / max(float(hb.max() - hb.min()), 1e-4)
    ao = np.clip(0.55 * ao + 0.45 * (0.34 + 0.66 * hn), 0.05, 1.0)

    R = np.array([0.55, 0.72, 0.42], np.float32)
    R /= np.linalg.norm(R)
    rim = (np.clip(N @ R, 0.0, 1.0) ** 2.4) * 0.8

    return N, ao, occ, specmask, rim, crack


def _bed_albedo(H: np.ndarray, ID: np.ndarray, colours: np.ndarray,
                tints: np.ndarray, mask: np.ndarray, spec: MaterialSpec,
                p: Dict, rng: np.random.Generator
                ) -> Tuple[np.ndarray, np.ndarray]:
    pal = PALETTE_RGB[spec.palette]
    hmax = max(float(H.max()), 1e-4)
    Hn = np.clip(H / hmax, 0, 1)

    N, ao, occ, specmask, rim, crack = _bed_lighting(H, spec, p, rng, ID)

    nc = len(pal)
    cidx_map = np.clip(colours[np.maximum(ID, 0)], 0, nc - 1)
    col = pal[cidx_map]
    tint_map = tints[np.maximum(ID, 0)]
    col = col * tint_map[..., None]

    # warm the sunlit tops toward the next palette stop
    nxt = pal[np.minimum(cidx_map + 1, nc - 1)]
    topm = np.clip(Hn * 1.9 - 0.18, 0, 1)[..., None] * 0.26
    col = col * (1 - topm) + nxt * topm
    mat_col = pal[min(spec.matrix_idx, nc - 1)] * tint_map[..., None] * 0.9
    col = np.where((ID < 0)[..., None], mat_col, col)

    if spec.strata > 0:
        yy = np.arange(H.shape[0], dtype=np.float32)[:, None] / H.shape[0]
        band = 0.5 + 0.5 * np.sin(yy * 14.0 * np.pi + 0.8)
        col *= (0.95 + 0.10 * band * spec.strata)[..., None]

    diff = np.clip(N @ np.array([-0.46, -0.64, 0.62], np.float32), 0, 1)
    shade = spec.ambient + spec.diffuse * diff
    col = col * shade[..., None]
    col *= (0.68 + 0.32 * ao)[..., None]
    col *= (1.0 - 0.58 * crack)[..., None]
    col *= (1.0 - occ[..., None] * 0.45)

    spec_col = rgb(spec.rim_color)
    col += (specmask * spec.specular * p.get("bake", 1.0))[..., None] * \
        (0.55 + 0.45 * spec_col)
    col += (np.clip(diff, 0, 1) ** 5 * 0.16)[..., None] * spec_col
    col += (rim * spec.rim_gain)[..., None] * rgb(spec.rim_color)

    # large-scale illumination that wraps seamlessly: one whole cycle per
    # tile in both axes, so the band has no screen-space gradient
    yy = np.arange(H.shape[0], dtype=np.float32)[:, None] / H.shape[0]
    xx = np.arange(H.shape[1], dtype=np.float32)[None, :] / H.shape[1]
    sky = sky_illumination(xx, yy)
    col *= (0.90 + 0.14 * sky)[..., None]
    col[..., 2] *= (1.02 - 0.06 * sky)

    grain = 1.0 + (fbm(H.shape[0], rng, 32, 3) - 0.5) * 0.11 * spec.detail_gain
    col *= grain[..., None]
    col *= spec.exposure
    col = np.clip(col, 0.0, 1.0)
    return col, N


def _glow_blob(cx, cy, radius, size, rng):
    R = int(radius * 2.6) + 2
    ys = np.arange(cy - R, cy + R + 1)
    xs = np.arange(cx - R, cx + R + 1)
    d = np.sqrt((ys[:, None] - cy) ** 2 + (xs[None, :] - cx) ** 2)
    core = smoothstep(radius, radius * 0.25, d)
    halo = np.exp(-(d / (radius * 1.8)) ** 2) * 0.55
    return ys % size, xs % size, np.clip(core + halo, 0, 1), core


def add_ore_flecks(col, H, ID, emissive, size, rng, spec):
    accent = rgb(spec.accent)
    n_clusters = 11
    for _ in range(n_clusters):
        cx, cy = rng.integers(0, size, 2)
        for _ in range(rng.integers(5, 9)):
            ox, oy = rng.normal(0, 5.0, 2)
            rad = rng.uniform(2.0, 4.0)
            iy, ix, glow, core = _glow_blob(int(cx + ox) % size, int(cy + oy) % size,
                                            rad, size, rng)
            yy, xx = np.ix_(iy, ix)
            emissive[yy, xx] += (core ** 1.6)[..., None] * accent * 1.25
            col[yy, xx] = np.clip(col[yy, xx] * (1 - core[..., None] * 0.55)
                                  + core[..., None] * (accent * 0.55 + 0.22), 0, 1)
            H[yy, xx] += core * 2.0
    return col, H, emissive


def _stamp_crystal(col, H, emissive, size, cx, cy, height, width, rng, spec):
    """Faceted crystal shard: hexagonal silhouette, hard facet split, glow rim."""
    pal = PALETTE_RGB[spec.palette]
    h, w = float(height), float(width)
    hgt, wid = col.shape[:2]
    R = int(h * 0.72 + w * 0.9) + 8
    x0, x1 = int(cx - R), int(cx + R)
    y0, y1 = int(cy - R), int(cy + R)
    if x0 < 0 or y0 < 0 or x1 >= wid or y1 >= hgt:
        return
    ly = (np.arange(y0, y1) - cy)[:, None].astype(np.float32)
    lx = (np.arange(x0, x1) - cx)[None, :].astype(np.float32)

    pts = np.array([[0, -0.52 * h], [0.44 * w, -0.10 * h], [0.36 * w, 0.40 * h],
                    [0, 0.50 * h], [-0.36 * w, 0.40 * h], [-0.44 * w, -0.10 * h]],
                   np.float32)
    abs_pts = np.stack([pts[:, 0] + cx - x0, pts[:, 1] + cy - y0], 1)
    m = np.zeros((y1 - y0, x1 - x0), np.uint8)
    cv2.fillPoly(m, [np.round(abs_pts).astype(np.int32)], 255, lineType=cv2.LINE_AA)
    mask = m.astype(np.float32) / 255.0

    # facets: dark left, mid right, bright core; cap catches the light
    left = mask * (lx < -0.05 * w)
    right = mask * (lx > 0.05 * w)
    core = mask * (np.abs(lx) <= 0.05 * w)
    cap = mask * (ly < -0.10 * h)
    f = left * 0.46 + right * 0.92 + core * 1.06
    f += cap * (0.16 + 0.22 * (ly < -0.30 * h))
    f += np.clip(0.12 * np.exp(-(lx / (0.22 * w)) ** 2), 0, 0.18)
    base = pal[4] * 0.55 + pal[5] * 0.45
    ccol = np.clip(base * f[..., None] + pal[-1] * 0.10, 0, 1)

    # rim outline + halo
    er = cv2.erode((mask > 0.5).astype(np.uint8), np.ones((3, 3), np.uint8))
    edge = np.clip(mask - er.astype(np.float32), 0, 1)
    edge = cv2.GaussianBlur(edge, (3, 3), 0)
    halo = cv2.GaussianBlur(mask, (0, 0), max(2.0, w * 0.28))
    halo = np.clip(halo * 1.5, 0, 1)
    contact = np.clip(cv2.dilate((mask > 0.5).astype(np.uint8),
                                 np.ones((7, 7), np.uint8)).astype(np.float32) - mask, 0, 1)
    contact = cv2.GaussianBlur(contact, (5, 5), 0) * 0.55

    ca = col[y0:y1, x0:x1]
    ce = emissive[y0:y1, x0:x1]
    ch = H[y0:y1, x0:x1]
    ca = ca * (1 - contact[..., None]) * 0.72 + ca * 0.28
    ca = np.where(mask[..., None] > 0.02, ccol, ca)
    ca = np.clip(ca + edge[..., None] * np.array([1.0, .82, .98]) * 0.45 +
                 halo[..., None] * pal[5] * 0.38, 0, 1)
    ce = np.clip(ce + (mask[..., None] * 0.24) * pal[5] * 1.4 +
                 (glow_col(halo, spec) * 0.5) * pal[4] * 1.2 +
                 (edge[..., None] * 0.8) * np.array([1.0, .86, 1.0]), 0, 1.6)
    shard = (0.42 + 0.58 * np.clip((0.5 * h - ly) / h, 0, 1))
    ch = ch * (1 - mask) + (ch * 0.35 + h * 0.55 * shard) * mask
    col[y0:y1, x0:x1] = ca
    emissive[y0:y1, x0:x1] = ce
    H[y0:y1, x0:x1] = ch

    # small chips at the base
    for _ in range(3):
        ox, oy = rng.normal(0, w * 0.75, 2)
        pxx, pyy = int(cx + ox) % wid, int(cy + oy) % hgt
        if 8 < pxx < wid - 8 and 8 < pyy < hgt - 8:
            rad = rng.uniform(1.0, 2.2)
            sy, sx, g, c0 = _glow_blob(pxx, pyy, rad, max(wid, hgt), rng)
            yy2, xx2 = np.ix_(sy, sx)
            emissive[yy2, xx2] += c0[..., None] * rgb(spec.accent) * 0.7


def glow_col(halo, spec):
    return halo[..., None]


def add_crystals(col, H, emissive, size, rng, spec):
    # darken the rubble bed so the emissive shards read as the hero material
    col *= 0.86
    # hero shards: tall, faceted, varied orientation
    for i in range(9):
        cx = rng.integers(int(size * .14), int(size * .86))
        cy = rng.integers(int(size * .16), int(size * .84))
        h = rng.uniform(0.18, 0.31) * size
        w = h * rng.uniform(0.40, 0.60)
        _stamp_crystal(col, H, emissive, size, cx, cy, h, w, rng, spec)
    # mid chips clustered around the heroes
    for _ in range(10):
        cx = rng.integers(0, size)
        cy = rng.integers(0, size)
        h = rng.uniform(0.08, 0.14) * size
        w = h * rng.uniform(0.38, 0.58)
        _stamp_crystal(col, H, emissive, size, cx, cy, h, w, rng, spec)
    # small glowing crumbs
    for _ in range(22):
        cx, cy = rng.integers(0, size, 2)
        h = rng.uniform(0.035, 0.075) * size
        w = rng.uniform(0.014, 0.028) * size
        _stamp_crystal(col, H, emissive, size, cx, cy, h, w, rng, spec)


# --------------------------------------------------------------------------
# Water and cavern special media
# --------------------------------------------------------------------------
def _render_water(size, rng, spec):
    """Glowing fluid: deep blue body, large foam cells, bright caustic rims,
    a wavy foam crest and sparse spray.  Every field is periodic."""
    pal = PALETTE_RGB[spec.palette]
    yy, xx = np.mgrid[0:size, 0:size].astype(np.float32)
    yn, xn = yy / size, xx / size

    # domain warp keeps the cell network organic and seamless
    warpx = (fbm(size, rng, 2, 4) - 0.5) * size * 0.14
    warpy = (fbm(size, rng, 2, 4) - 0.5) * size * 0.10
    px = (xx + warpx) % size
    py = (yy + warpy) % size

    # large rounded foam cells (reference reads ~40-60px cells at 512)
    ncell = 58
    pts = rng.random((ncell, 2), np.float32) * size
    f1 = np.full((size, size), 1e9, np.float32)
    f2 = np.full((size, size), 1e9, np.float32)
    for cx, cy in pts:
        dx = np.abs(px - cx)
        dy = np.abs(py - cy) * 1.12
        dx = np.minimum(dx, size - dx)
        dy = np.minimum(dy, size - dy)
        d = np.sqrt(dx * dx + dy * dy)
        nf2 = np.minimum(f2, np.maximum(f1, d))
        f1 = np.minimum(f1, d)
        f2 = nf2

    xw = spec.extra
    rw = size * xw.get("w_rim", 0.007)
    rim = 1.0 - smoothstep(0.0, rw, f2 - f1)
    rim = np.clip(rim, 0, 1)
    interior = 1.0 - rim

    # per-cell luminance -> broad low-frequency patches under the foam
    lights = rng.uniform(0.62, 1.18, ncell).astype(np.float32)
    nearest = np.zeros((size, size), np.int32)
    f1b = np.full((size, size), 1e9, np.float32)
    for i, (cx, cy) in enumerate(pts):
        dx = np.abs(px - cx)
        dy = np.abs(py - cy) * 1.12
        dx = np.minimum(dx, size - dx)
        dy = np.minimum(dy, size - dy)
        d = np.sqrt(dx * dx + dy * dy)
        hit = d < f1b
        f1b = np.where(hit, d, f1b)
        nearest = np.where(hit, i, nearest)
    cell_light = lights[nearest]

    # deep body grading: dark cell centres -> saturated blue at the rims
    # deep dark pools raise contrast and reuse the dark ramp stop
    deep = np.clip(smoothstep(0.60, 0.80, fbm(size, rng, 3, 3)) *
                   xw.get("w_deep", 0.65), 0, 1)
    t = np.clip(f1 / (size * 0.085), 0, 1)
    body = pal[xw.get("w_dark", 2)] * (1 - t[..., None]) + \
        pal[xw.get("w_mid", 3)] * t[..., None]
    body = body * (0.85 + 0.45 * cell_light[..., None])
    body = body * (1 - deep[..., None] * 0.55) + \
        pal[1] * deep[..., None] * 0.30
    swell = 0.5 + 0.5 * np.sin(2 * np.pi * (yn * 2.0 + xn * 1.0) + 1.2)
    body = body * (0.88 + 0.24 * swell[..., None])

    # caustic rims: cyan lines with a hot near-white core and a soft bloom
    rim_hi = rim ** 1.3
    bloom = np.clip(wrap_blur(rim, 3) * 1.35, 0, 1)
    col = body * (1 - rim_hi[..., None] * 0.92) + pal[5] * rim_hi[..., None]
    col += bloom[..., None] * pal[4] * 0.55
    hot = np.clip((cell_light - 1.02) * 4.0, 0, 1) * rim_hi
    col += hot[..., None] * np.array([0.45, 0.92, 1.0]) * 0.30
    # cell-centre highlights where light pools
    pool = np.clip((1 - t) ** 6 * (cell_light - 0.75) * 1.6, 0, 1)
    col += pool[..., None] * pal[3] * 0.30

    # broad periodic swell (2 cycles) for vertical variation without a seam
    band = 0.5 + 0.5 * np.sin(2 * np.pi * yn * 2.0 + 1.1)
    col *= (0.94 + 0.12 * band[..., None])

    # spray / star sparkles
    spark = (rng.random((size, size)) > 0.9982).astype(np.float32)
    spark = wrap_blur(spark, 1) * 9.0
    col += spark[..., None] * (pal[5] * 0.8 + 0.15)
    col *= (1.0 - 0.04 * yn)[..., None]

    H = (0.5 + 1.4 * fbm(size, rng, 5, 4) + rim * 2.4).astype(np.float32)
    H = wrap_blur(H, 1)
    N, ao, occ, specmask, riml, crack = _bed_lighting(H, spec, {"bake": 1.0}, rng)
    wet = np.ones((size, size), np.float32)
    emissive = np.clip(((rim ** 3.2) * 0.34 +
                        spark * 0.55)[..., None] *
                       (pal[4] * 0.75 + np.array([0.04, 0.20, 0.30])), 0, 1.4)
    return {
        "albedo": np.clip(col * spec.exposure, 0, 1), "height": H, "normal": N,
        "ao": np.clip(ao, 0.35, 1.0),
        "roughness": np.clip(0.05 + rim * 0.08 + t * 0.04, 0, 1),
        "emissive": emissive, "wetness": wet,
        "fog": np.clip(0.40 + (fbm(size, rng, 3, 3) - 0.5) * 0.75, 0, 1),
        "transmittance": np.clip(0.55 + rim * 0.45, 0, 1),
        "mask": np.ones((size, size), np.float32),
    }


def _render_cavern(size, rng, spec):
    """Distant cave fill: near-flat dark void with a few soft rounded masses,
    low contrast, no busy high-frequency detail."""
    pal = PALETTE_RGB[spec.palette]
    yy, xx = np.mgrid[0:size, 0:size].astype(np.float32)
    yn, xn = yy / size, xx / size

    def wrapped_delta(a, b):
        d = np.abs(a - b)
        return np.minimum(d, size - d)

    # base gradient: deep navy at the dark band, warmer mineral haze in the
    # lit band. The light coordinate is a whole cycle of a cosine so the
    # gradient repeats after one tile: a monotonic ramp leaves a hard join
    # wherever the surface wraps.
    lit = 0.5 - 0.5 * np.cos(2.0 * np.pi * yn)
    grad = np.clip(0.40 + 0.95 * lit, 0, 1)
    col = pal[0] * (1 - grad[..., None]) + pal[3] * grad[..., None]
    H = (2.0 + 3.0 * fbm(size, rng, 2, 2)).astype(np.float32)

    # two depth layers of large, soft rounded rock masses
    xk = spec.extra
    layers = [
        (7, (0.16, 0.32), (0.11, 0.21), [1, 2, 2, 3, 3, 4],
         xk.get("cav_s1", 0.74), xk.get("cav_b1", 0.7)),
        (5, (0.11, 0.21), (0.07, 0.14), [2, 3, 3, 4, 5],
         xk.get("cav_s2", 0.88), xk.get("cav_b2", 1.6)),
    ]
    xk = spec.extra
    cs_g = xk.get("cav_contour", 0.55)
    csil = np.zeros((size, size), np.float32)
    for n_mass, rx_r, ry_r, palette_idx, strength, blur in layers:
        for i in range(n_mass):
            cx, cy = rng.uniform(0, size, 2)
            rx = rng.uniform(*rx_r) * size
            ry = rng.uniform(*ry_r) * size
            dx = wrapped_delta(np.arange(size, dtype=np.float32)[None, :], cx)
            dy = wrapped_delta(np.arange(size, dtype=np.float32)[:, None], cy)
            d = np.sqrt((dx / rx) ** 2 + (dy / ry) ** 2)
            d = d + (fbm(size, rng, 2, 3) - 0.5) * 0.16
            m = smoothstep(1.06, 0.62, d) * strength
            if blur > 0:
                m = wrap_gauss(m, blur)
            tint = pal[palette_idx[i % len(palette_idx)]]
            shade = 0.34 + 0.66 * smoothstep(1.0, 0.45, d)
            col = col * (1 - m[..., None]) + \
                (tint * shade[..., None]) * m[..., None]
            H += m * rng.uniform(2.0, 5.0)
            # faint cool rim on the upper-left shoulder of each mass
            rim = np.clip(m - np.roll(m, (4, 4), (0, 1)), 0, 1)
            rim = wrap_gauss(rim, 6.0)
            col += rim[..., None] * pal[5] * 0.55
            # accumulate silhouette contour for the crisp boundary line
            gx = (np.roll(m, -1, 1) - np.roll(m, 1, 1)) * 0.5
            gy = (np.roll(m, -1, 0) - np.roll(m, 1, 0)) * 0.5
            csil = np.clip(csil + np.sqrt(gx * gx + gy * gy) * 1.4, 0, 1)

    # very soft sediment haze / fog bank
    fog = np.clip(0.34 + 0.62 * fbm(size, rng, 2, 3), 0, 1)
    col = col * (0.86 + 0.18 * fog[..., None])

    # vertical light rule over the same periodic light coordinate: the dark
    # band reads as cave void, the lit band as the floor below
    col = col * (0.42 + 0.58 * smoothstep(0.10, 0.95, lit))[..., None]
    col += pal[4][None, None, :] * (0.20 * smoothstep(0.55, 1.0, lit))[..., None]

    # gentle large-scale mottling only; no hard strata
    mottle = fbm(size, rng, 3, 3) - 0.5
    col *= (0.92 + 0.16 * mottle)[..., None]

    # nested pebble clusters riding on the masses: a two-level cascade of
    # crisp sub-silhouettes that steeps the detail spectrum like the reference
    ccl = xk.get("cav_clusters", 0.0)
    if ccl > 0:
        for cells, rr in ((40, 0.50), (92, 0.54)):
            f = fbm(size, rng, cells, 3)
            bmask = (f > rr).astype(np.float32)          # binary: crisp silhouettes
            t2 = (pal[3] * 0.75 + pal[4] * 0.25)
            fill = smoothstep(rr + 0.010, rr + 0.10, f) * bmask
            col = col * (1 - fill[..., None] * 0.50 * ccl) + \
                (t2 * 0.72)[None, None, :] * (fill * ccl)[..., None]
            # exact 1-2 px contour: lit on the lower-left, dark on the upper-right
            b_line = bmask - np.roll(bmask, 3, (0, 1))
            lit = np.clip(b_line, 0, 1)
            dark = np.clip(-b_line, 0, 1)
            col = col * (1 - dark[..., None] * 0.55 * ccl) + \
                lit[..., None] * pal[5] * 0.40 * ccl

    # crisp boundary contour (dark line + lit rim) for readable silhouettes
    csil = wrap_gauss(csil, 0.8)
    col = col * (1 - csil[..., None] * 0.55) + \
        csil[..., None] * pal[5] * (xk.get("cav_contour", 0.55)) * 0.55
    # sparse mineral grain: sharp but sparse -> matches the reference's
    # fine-detail energy without flattening the detail spectrum
    fine = fbm(size, rng, 96, 4) - 0.5
    gmask = smoothstep(0.30, 0.46, fbm(size, rng, 5, 3))
    col *= (1.0 - xk.get("cav_fine", 0.09) * gmask * (0.5 - fine))[..., None]

    H = wrap_blur(H, 2)
    ao = np.clip(0.50 + 0.50 * (H / max(float(H.max()), 1e-4)), 0, 1)
    return {
        "albedo": np.clip(col * spec.exposure, 0, 1), "height": H,
        "normal": _bed_lighting(H, spec, {"bake": .35}, rng)[0],
        "ao": ao,
        "roughness": np.clip(spec.roughness_base +
                             (fbm(size, rng, 8, 3) - 0.5) * 0.06, 0, 1),
        "emissive": np.zeros((size, size, 3), np.float32),
        "wetness": np.zeros((size, size), np.float32),
        "fog": np.clip(fog * 0.85 + 0.06, 0, 1),
        "transmittance": np.zeros((size, size), np.float32),
        "mask": np.ones((size, size), np.float32),
    }


def water_display(albedo: np.ndarray, seed: int = 7) -> np.ndarray:
    """Display-only water swatch with a wave crest and dark sky band.

    The shipped water channel stays seamless; this card is presentation art,
    mirroring the reference sheet's wave-topped swatch.
    """
    h, w = albedo.shape[:2]
    rng = np.random.default_rng(seed + 404)
    pal = PALETTE_RGB["water"]
    yy, xx = np.mgrid[0:h, 0:w].astype(np.float32)
    yn = yy / h
    col = albedo.copy()

    crest_y = (0.130 + (fbm(w, rng, 3, 4) - 0.5) * 0.05)[0, :]
    rel = yn - crest_y[None, :]
    above = smoothstep(0.003, -0.003, rel)
    foam = np.exp(-(rel / 0.006) ** 2) * (0.55 + 0.7 * fbm(w, rng, 30, 2)[0, :][None, :])
    foam = np.clip(foam * 1.8, 0, 1.4)
    glow = np.exp(-(np.clip(rel, 0, 1) / 0.060) ** 2) * (rel > 0)
    sm = max(h, w)
    sky_m = fbm(sm, rng, 4, 4)[0:h, 0:w]
    sky = pal[0] * (0.30 + 0.20 * sky_m)[..., None]
    col = col * (1 - above[..., None] * 0.95) + sky * above[..., None]
    col = col * (1 - foam[..., None] * 0.95) + pal[-1] * foam[..., None] * 1.05
    col += glow[..., None] * pal[4] * 0.42
    return np.clip(col, 0, 1)


# --------------------------------------------------------------------------
# Public material renderer
# --------------------------------------------------------------------------
CHANNELS = ["albedo", "normal", "emissive", "height", "ao", "roughness",
            "material_id", "wetness", "fog", "transmittance"]


def render_material(name: str, size: int = 512, seed: int = 1,
                    params: Dict | None = None) -> Dict[str, np.ndarray]:
    spec = MATERIAL_SPECS[name]
    p = {"gravel": 1.0, "bake": 1.0, "scale": 1.0, "detail": 1.0}
    if params:
        p.update(params)
    rng = np.random.default_rng(seed)

    if spec.medium == "water":
        out = _render_water(size, rng, spec)
    elif spec.medium == "cavern":
        out = _render_cavern(size, rng, spec)
    else:
        H, ID, colours, tints, mask = _pebble_field(size, rng, spec, p)
        col, N = _bed_albedo(H, ID, colours, tints, mask, spec, p, rng)
        emissive = np.zeros((size, size, 3), np.float32)

        if spec.emissive == "ore":
            col, H, emissive = add_ore_flecks(col, H, ID, emissive, size, rng, spec)
            N = _bed_lighting(H, spec, p, rng, ID)[0]
        elif spec.emissive == "crystal":
            add_crystals(col, H, emissive, size, rng, spec)
            N = _bed_lighting(H, spec, p, rng, ID)[0]

        _, ao, occ, _, rim, crack = _bed_lighting(H, spec, p, rng, ID)
        Hn = H / max(H.max(), 1e-4)
        rough = np.clip(spec.roughness_base +
                        (fbm(size, rng, 8, 3) - 0.5) * spec.roughness_var * 2 +
                        crack * 0.15 - Hn * 0.10, 0.05, 1.0)

        wet = np.zeros((size, size), np.float32)
        if spec.wet_mask:
            wm = fbm(size, rng, 2, 4)
            patch = smoothstep(0.52, 0.72, wm)
            # water pools in cavities: blend the patch field with the AO
            pool = np.clip(1.0 - ao, 0.0, 1.0)
            wet = np.clip(patch * (0.30 + 0.70 * pool) + 0.10 * pool,
                          0.0, 0.95) + 0.05
            col = col * (1 - wet[..., None] * 0.22) + \
                np.array([0.02, 0.05, 0.08]) * wet[..., None] * 0.15
            rough = rough * (1 - wet * 0.45)

        fog = np.clip(0.40 + (fbm(size, rng, 3, 4) - 0.5) *
                      2.6 * max(spec.fog_gain, 0.28) + 0.06, 0, 1)
        trans = np.clip(spec.transmittance_gain + wet * 0.18 +
                        emissive.mean(axis=2) * 0.25, 0, 1)
        out = {"albedo": np.clip(col, 0, 1), "height": H, "normal": N,
               "ao": ao, "roughness": rough, "emissive": np.clip(emissive, 0, 1),
               "wetness": wet, "fog": fog, "transmittance": trans, "mask": mask}

    out["material_id"] = (np.ones((size, size, 3), np.float32) *
                          (np.array(MATERIAL_IDS[name], np.float32) / 255.0))
    out["meta"] = {
        "name": name, "size": size, "seed": seed,
        "palette": PALETTES[spec.palette],
        "params": p,
    }
    return out


# --------------------------------------------------------------------------
# Encoding helpers
# --------------------------------------------------------------------------
def to_u8(img: np.ndarray) -> np.ndarray:
    return (np.clip(img, 0, 1) * 255.0 + 0.5).astype(np.uint8)


def encode_normal(N: np.ndarray) -> np.ndarray:
    return to_u8(N * 0.5 + 0.5)


def encode_gray(g: np.ndarray) -> np.ndarray:
    a = g.astype(np.float32)
    lo, hi = float(a.min()), float(a.max())
    if hi - lo < 1e-6:
        hi = lo + 1.0
    return to_u8((a - lo) / (hi - lo))


def _tuft(size: int, rng: np.random.Generator, spec: MaterialSpec,
          params: Dict, shape: str = "blob") -> np.ndarray:
    """Organic mash shape used for piles / blobs / bridges."""
    yy, xx = np.mgrid[0:size, 0:size].astype(np.float32)
    X, Y = xx / size, yy / size
    n = fbm(size, rng, 3, 4) - 0.5
    if shape == "blob":
        d = np.sqrt(((X - .5) / .40) ** 2 + ((Y - .53) / .34) ** 2)
        d = d + n * 0.28
        m = smoothstep(1.0, 0.92, d)
    elif shape == "mash":
        # wide irregular pile with a flatter base
        d = np.sqrt(((X - .5) / .52) ** 2 + ((Y - .62) / .40) ** 2)
        d = d + n * 0.34
        d += np.clip((Y - .62) * 1.2, -0.3, 0.4)
        m = smoothstep(1.0, 0.88, d)
    elif shape == "strip":
        d = np.abs(Y - .55) + n * 0.22
        m = smoothstep(0.30, 0.22, d)
    else:
        m = smoothstep(1.0, 0.9, np.sqrt((X - .5) ** 2 + (Y - .5) ** 2) * 1.8)
    return np.clip(m, 0, 1).astype(np.float32)
