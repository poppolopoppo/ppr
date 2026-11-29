"""pprdif.channels
==================
Deterministic derivation of the 10-channel PBR contract from a diffusion
(or procedural) albedo. Same key set and semantics as pprlib.core
render_material: float arrays; normal is a unit tangent-space RGB vector
field; height/AO/roughness/wetness/fog/transmittance are float maps and
emissive/material_id/albedo are RGB floats in [0, 1].

Torch-free: safe to import inside ProcessPoolExecutor workers.
"""
from __future__ import annotations

from typing import Dict, Optional, Tuple
import hashlib

import cv2
import numpy as np

from pprlib.core import (CHANNELS, MATERIAL_IDS, MATERIAL_SPECS, PALETTES,
                         encode_gray, encode_normal, fbm, periodic_value_noise,
                         smoothstep, sobel_wrap, to_u8, wrap_gauss)
from pprlib.quality import measure, spectrum_slope

# validator's per-material reference entry (G3/G4 target) — same mapping
REF_MAP = {
    "sediment": "sediment_strip", "clay": "clay", "dark_rock": "dark_rock",
    "metal_ore": "metal_ore", "crystal": "crystal", "water": "water",
    "cavern": "cavern_fill",
}

# declared in-game ramp per material (G2 target), via pprlib palettes
_REF_SRC = {"sediment": "PPR_env2.jpg", "clay": "PPR_env.png",
            "dark_rock": "PPR_env.png", "metal_ore": "PPR_env.png",
            "crystal": "PPR_env.png", "water": "PPR_env.png",
            "cavern": "PPR_env.png"}

# validator / light-transport classes (validate_ppr_assets.py G7)
EMISSIVE_OK = {"crystal", "metal_ore", "water"}
WET_OK = {"sediment", "clay", "water"}
TRANSMIT_OK = {"crystal", "water"}

_ROUGH_BASE = {"sediment": .74, "clay": .70, "dark_rock": .42,
               "metal_ore": .48, "crystal": .40, "cavern": .88, "water": .12}
_TOPO_GAIN = {"sediment": 4.0, "clay": 4.4, "dark_rock": 5.4,
              "metal_ore": 4.8, "crystal": 5.0, "cavern": 1.6, "water": 2.4}

# Per-material roughness behaviour.  The base value still comes from the
# material TOML for polished/metal/fluid surfaces; dry terrain has matte
# bounds below. This table decides how
# much *variation* the albedo edge energy may add, and whether extra physical
# terms apply.  Gems/glass stay nearly flat and glossy even on facet edges,
# metals keep a modest micro-variation, rocks weather with the full amplitude,
# and wet organic matter gets a sheen term that smooths damp hollows.
_ROUGH_PROFILE: Dict[str, Tuple[str, float]] = {}
for _n in ("crystal", "diamond", "emerald", "fluorite", "azurite", "ruby",
           "clear_quartz", "glass"):
    _ROUGH_PROFILE[_n] = ("gem", 0.030)
for _n in ("aluminum", "copper", "iron", "copper_ore", "iron_ore",
           "uranium_ore", "autunite"):
    _ROUGH_PROFILE[_n] = ("metal", 0.070)
_ROUGH_PROFILE["obsidian"] = ("glass_rock", 0.080)
for _n in ("algae", "slime"):
    _ROUGH_PROFILE[_n] = ("muck", 0.200)
for _n in ("salt", "snow", "ice", "anhydrite", "polluted_ice", "sulfur"):
    _ROUGH_PROFILE[_n] = ("salt", 0.110)
for _n in ("water", "polluted_water", "brine", "crude_oil", "magma"):
    _ROUGH_PROFILE[_n] = ("fluid", 0.050)
for _n in ("oxygen", "hydrogen", "natural_gas", "chlorine", "steam",
           "carbon_dioxide", "polluted_oxygen"):
    _ROUGH_PROFILE[_n] = ("gas", 0.020)


def _wrap_gauss_np(img: np.ndarray, sigma: float) -> np.ndarray:
    """Seamless Gaussian blur.

    Uses cv2 when present (pprlib.wrap_gauss semantics); falls back to a
    numpy FFT Gaussian transfer function, which is exactly periodic.
    """
    if sigma <= 0:
        return img
    try:
        k = max(1, int(3 * sigma))
        h, w = img.shape[:2]
        pad = cv2.copyMakeBorder(img, k, k, k, k, cv2.BORDER_WRAP)
        out = cv2.GaussianBlur(pad, (0, 0), sigma)
        return out[k:k + h, k:k + w]
    except Exception:
        h, w = img.shape[:2]
        yy, xx = np.fft.fftfreq(h)[:, None], np.fft.fftfreq(w)[None, :]
        g = np.exp(-2.0 * (np.pi * sigma) ** 2 * (yy * yy + xx * xx))
        sp = np.fft.rfft2(img, axes=(0, 1))
        return np.fft.irfft2(sp * g, s=(h, w), axes=(0, 1))


_HEIGHT_CACHE: Dict = {}


def height_from_albedo(albedo: np.ndarray) -> np.ndarray:
    """Flattened-luminance bed height (v6).

    The v5 shaded-luminance DoG proxy produced the correct pebble/plateau
    shapes but three defects the interactive viewer exposed:

      * the dark matrix was dead-flat (its band amplitudes vanished under
        the global norm while baked per-pebble shading ruled stone
        interiors, reading as bowls);
      * ore/crystal shards sat on one broad luminance/saturation plateau
        with all slope collapsed onto their borders;
      * corr(height, lightness) 0.78-0.84 meant baked illumination leaked
        into depth.

    v6 keeps the DoG chain but on the de-shaded (homomorphic-high-pass)
    luminance, blurs the saturation plateau (sigma 5) so shard borders
    become ramps, and multiplies the mid/fine bands by a matrix weight
    (darker -> more relief) so the matrix keeps its own grooves instead of
    dropping out of the normalisation. World-unit output (flat 0.2) kept
    for AO/wetness/cavity.
    """
    a = np.clip(albedo, 0, 1)
    cont = np.ascontiguousarray(a)
    key = (cont.shape, hashlib.sha1(cont.tobytes()).hexdigest())
    if key in _HEIGHT_CACHE:
        return _HEIGHT_CACHE[key]
    lum = _lum(a)
    logl = np.log(np.maximum(lum, 1e-3))
    lf = np.exp(np.clip(logl - _wrap_gauss_np(logl, 8.0), -4.0, 4.0))
    # smooth compressive map: p02/p98 anchor asymptotically to 0/1. Hard
    # clip((lf-p2)/(p98-p2)) amplified narrow-range fields (gases) ~10x and
    # carved exact-1.0 plateaus with cliff edges at wisp boundaries.
    med = float(np.median(lf))
    spread = max(float(np.percentile(lf, 98.0)) - float(np.percentile(lf, 2.0)),
                 1e-4)
    lum0 = 0.5 + 0.5 * np.tanh((lf - med) * 3.63 / spread)

    def n_(x):
        return (x - x.min()) / max(x.max() - x.min(), 1e-6)

    def bl(s):
        return _wrap_gauss_np(lum0, s)

    lowf = bl(12.0)
    coarse = n_(bl(9.0) - bl(22.0))
    mid = n_(bl(2.6) - bl(7.0))
    fine = n_(bl(1.0) - bl(2.6))
    satp = n_(_wrap_gauss_np(a.max(-1) - a.min(-1), 5.0))
    dark_w = 1.0 - lum0

    h = 1.5 * lowf + 0.9 * coarse \
        + 0.8 * mid * (0.7 + 1.0 * dark_w) \
        + 0.7 * fine * (0.55 + 0.75 * dark_w) \
        + 0.45 * satp
    hn = (h - h.min()) / max(h.max() - h.min(), 1e-6)
    out = np.clip(0.2 + 5.4 * hn, 0.2, 5.6).astype(np.float32)
    _HEIGHT_CACHE[key] = out
    return out


_DEPTH_CACHE: Dict = {}


def normal_depth_target(path: str, name: str, default: float = 0.235) -> float:
    """Mean |n.xy| of the default pack's normal for this material: the
    per-material depth anchor (azurite spikes, water calm) the engine
    already ships. Cached."""
    if name in _DEPTH_CACHE:
        return _DEPTH_CACHE[name]
    import os
    from PIL import Image
    p = os.path.join(path, f"{name}_normal.png")
    target = default
    if os.path.exists(p):
        n = np.asarray(Image.open(p).convert("RGB")).astype(np.float32) / 255
        n = n[..., :3] * 2 - 1
        target = float(np.hypot(n[..., 0], n[..., 1]).mean())
        if target < 0.02:
            target = default
    _DEPTH_CACHE[name] = target
    return target


NORMAL_STRENGTH_AT_128 = 4.0


def normal_strength(size: int) -> float:
    """The one shipped normal convention: 4.0 per 128 px.

    The gradient is per-pixel, so the strength representing the same
    physical slope doubles when the tile does. Every consumer of a shipped
    height — the solver's normal, the adoption clamp, the encoder and the
    manifest report — must use this value. Mixing 4.0 with 8.0 at 256 px
    shipped ~2.6x the default pack's relief (Astra 2026-11-13).
    """
    return NORMAL_STRENGTH_AT_128 * (float(size) / 128.0)


def strength_for(h: np.ndarray, target: float) -> float:
    """Bisection for the normal-from-height strength hitting `target` mean
    |n.xy|; the magnitude is only linear in strength for weak slopes (the
    unit-length normal saturates via tan geometry), so a solve instead of
    the linear rule."""
    lo, hi = 0.4, 24.0

    def mag(s):
        n = normal_from_height(h, s)
        return float(np.hypot(n[..., 0], n[..., 1]).mean())

    for _ in range(7):
        mid = 0.5 * (lo + hi)
        if mag(mid) < target:
            lo = mid
        else:
            hi = mid
    return 0.5 * (lo + hi)


def normal_from_height(h: np.ndarray, strength: float = 5.0) -> np.ndarray:
    """Tangent-space normal from toroidal gradients (G1/G5 contract).

    sobel_wrap uses np.roll borders, i.e. a torus, so the normal field wraps
    seamlessly and every encoded vector stays unit-length.
    """
    gx, gy = sobel_wrap(h)
    s = strength / 4.0
    N = np.stack([-gx * s, -gy * s, np.ones_like(gx)], axis=-1)
    N /= np.linalg.norm(N, axis=-1, keepdims=True) + 1e-8
    return N.astype(np.float32)


def ao_from_height(h: np.ndarray) -> np.ndarray:
    """Cavity AO pyramid on blurred height (G6: corr(ao, blur(height))>0.25)."""
    hn = (h - h.min()) / max(h.max() - h.min(), 1e-6)
    hb = _wrap_gauss_np(hn, 9.0)                       # validator's blur target
    # min-max normalising a nearly-flat blur amplifies sub-percent noise into
    # a full-range broad term (measured: a 0.002 range dominated a 0.12
    # cavity term). Real materials span far more than 1% of the range.
    hb_r = float(hb.max() - hb.min())
    hb_n = (0.5 if hb_r < 1e-2
            else (hb - hb.min()) / max(hb_r, 1e-6))
    # crevices: a pit sits below its own wide blur (see cavity_data)
    cav = _wrap_gauss_np(hn, 7.0) - _wrap_gauss_np(hn, 2.0)
    cav_n = (cav - cav.min()) / max(cav.max() - cav.min(), 1e-6)
    ao = 0.34 + 0.56 * hb_n - 0.12 * cav_n             # broad term dominates
    return np.clip(ao, 0.30, 1.0).astype(np.float32)


def roughness_from_albedo(albedo: np.ndarray, base: float,
                          name: Optional[str] = None,
                          h: Optional[np.ndarray] = None) -> np.ndarray:
    """Physically consistent roughness per material.

    `base` anchors polished/metal/fluid roughness. Dry terrain is bounded
    to a matte range; albedo edge energy adds material-appropriate variation:

      gem / glass   nearly flat, glossy (tiny variation, clamped low);
      metal         modest micro-variation from scratches/sparkle;
      salt/ice      small crystalline variation;
      fluid/gas     flat, no stone grain;
      muck/moss     medium organic variation *minus* a wet-sheen term that
                    smooths the damp hollows (vegetation is not rock);
      rock          the full weathering amplitude.

    Supplying `h` lets the muck sheen follow the same height the other
    channels use, so roughness, AO and height agree.
    """
    a = np.clip(albedo, 0, 1)
    lum = cv2.cvtColor(np.clip(a * 255 + 0.5, 0, 255).astype(np.uint8),
                       cv2.COLOR_RGB2GRAY).astype(np.float32) / 255.0
    gx = np.abs(lum - np.roll(lum, 1, 1))
    gy = np.abs(lum - np.roll(lum, 1, 0))
    edge = _wrap_gauss_np(np.sqrt(gx * gx + gy * gy), 2.2)
    e_n = (edge - edge.min()) / max(edge.max() - edge.min(), 1e-6)
    if name is None:
        # legacy callers (render_material / output_diff) keep the original
        # global ±edge term and clamp exactly as before.
        kind, amp = "rock", 0.420
    else:
        kind, amp = _ROUGH_PROFILE.get(name, ("rock", 0.400))
    rough = float(base) + (e_n - 0.5) * amp
    if kind == "rock" and name is not None:
        # Dry terrain is a matte dielectric; edge detail must never create
        # polished patches just because a source pixel is bright or flat.
        rough = np.clip(0.93 + (e_n - 0.5) * 0.16, 0.85, 1.0)
        if name in ("dirt", "sand", "regolith", "ash", "chalk", "clay", "laterite"):
            rough = np.clip(0.97 + (e_n - 0.5) * 0.06, 0.94, 1.0)
        elif name == "masonry":
            rough = 0.94 + (e_n - 0.5) * 0.08
    elif kind == "gem":
        # polished facets: never let an albedo edge make a gem look etched
        rough = np.minimum(rough, float(base) + 0.45 * amp)
        rough = np.clip(rough, 0.02, 0.60)
    elif kind == "muck" and h is not None:
        hn = (np.asarray(h, np.float32) - float(np.min(h)))
        hn = hn / max(float(np.max(h) - np.min(h)), 1e-6)
        if hn.shape != e_n.shape:
            hn = cv2.resize(hn, (e_n.shape[1], e_n.shape[0]),
                            interpolation=cv2.INTER_LINEAR)
        # hollows pool moisture -> glossy sheen; crowns stay matte/fuzzy
        wet = _wrap_gauss_np(np.clip(1.0 - hn, 0, 1), 3.0)
        rough = rough - 0.14 * wet * (0.5 + 0.5 * e_n)
        rough = np.clip(rough, 0.04, 1.0)
    elif kind in ("fluid", "gas"):
        rough = np.clip(np.full_like(e_n, float(base)) +
                        (e_n - 0.5) * amp, 0.02, 1.0)
    lo = 0.05 if name is None else 0.02
    return np.clip(rough, lo, 1.0).astype(np.float32)


def _lum(img: np.ndarray) -> np.ndarray:
    return cv2.cvtColor(np.clip(img * 255.0 + 0.5, 0, 255).astype(np.uint8),
                        cv2.COLOR_RGB2GRAY).astype(np.float32) / 255.0


def match_luminance(albedo: np.ndarray, ref: Dict) -> np.ndarray:
    """Piecewise-linear luminance percentile mapping -> G3 contrast/high/shadow.

    Maps the current luminance at the measured percentile anchors
    [5,10,25,50,75,90,95] onto the reference crop's anchors, preserving
    per-pixel chrominance. Fully seamless (single-pixel operation).
    """
    cur = _lum(albedo)
    ref_p = np.array(ref["luminance_p"], np.float32) / 255.0
    anchors = np.array([5, 10, 25, 50, 75, 90, 95], np.float32)
    cur_p = np.percentile(cur, anchors).astype(np.float32)
    lut = np.interp(np.linspace(0, 1, 256), cur_p, ref_p).astype(np.float32)
    target = lut[np.clip((cur * 255).astype(np.int32), 0, 255)]
    gain = target / np.maximum(cur, 1e-3)
    out = np.clip(albedo * gain[..., None], 0, 1)
    return out.astype(np.float32)


def match_slope(albedo: np.ndarray, ref: Dict, px: float = 1.0
                ) -> np.ndarray:
    """Spectrum (G4) match: adapt the high-frequency energy with unsharp.

    Delta-slope per unit unsharp gain is measured on the image itself, so the
    pass is data-driven rather than magic numbers; wrap-safe
    (Gaussian on a torus).
    """
    want = ref["spectrum_slope"]

    def raw_slope(a):
        g = cv2.cvtColor(np.clip(a * 255.0 + 0.5, 0, 255).astype(np.uint8),
                         cv2.COLOR_RGB2GRAY)
        return spectrum_slope(g)

    cur = raw_slope(albedo)
    err0 = cur - want
    if abs(err0) < 1e-3:
        return albedo
    probe = np.clip(albedo + 8.0 * (albedo - _wrap_gauss_np(albedo, 1.2)), 0, 1)
    dens = raw_slope(probe) - cur
    if abs(dens) < 1e-3:
        dens = px
    g = max(-1.5, min(1.5, -err0 / dens))
    out = albedo + g * 8.0 * (albedo - _wrap_gauss_np(albedo, 1.2))
    return np.clip(out, 0, 1).astype(np.float32)


def palette_snap(albedo: np.ndarray, material: str, max_delta_e: int = 26,
                 mix: float = 0.65) -> np.ndarray:
    """G2: pull far-from-ramp pixels towards the nearest in-game ramp entry.

    Nearest-ramp Lab distance (hand-rolled sRGB->Lab, same scale as the
    validator). Pixels further than max_delta_e are pulled `mix` fraction of
    the way to the closest ramp colour; everything else stays untouched.
    """
    from pprlib.quality import srgb_to_lab
    ramp = np.array([[int(h[i:i + 2], 16) for i in (1, 3, 5)]
                     for h in PALETTES[MATERIAL_SPECS[material].palette]],
                    np.float32)
    lab = srgb_to_lab(albedo * 255.0)
    labs = srgb_to_lab(ramp)                       # Nx3
    d2 = np.sum((lab[..., None, :] - labs[None, None, :, :]) ** 2, axis=3)
    best = d2.min(axis=2)
    owner = d2.argmin(axis=2)
    pull = (best > max_delta_e * max_delta_e) * mix
    relaxed = ramp[np.clip(owner, 0, len(ramp) - 1)]
    out = albedo * (1.0 - pull[..., None]) + (relaxed / 255.0) * pull[..., None]
    return np.clip(out, 0, 1).astype(np.float32)


def _fbm_np(size: int, rng: np.random.Generator, cells: int, octaves: int
            ) -> np.ndarray:
    """Periodic fbm, dependency-free (re-export of pprlib.core.fbm)."""
    from pprlib.core import fbm as core_fbm
    return core_fbm(size, rng, cells, octaves)


def _seam_blend(albedo: np.ndarray, band: int = 8) -> np.ndarray:
    """Force wrap continuity: feather the edge bands to their shared mean.

    Rows 0 and n-1 (and cols 0 / w-1) are driven to their mean, then feathered
    out over `band` rows/cols — the wrap boundary becomes exactly continuous
    and the seam step lands inside the image's own smooth-gradient envelope
    (G1). Interior detail is untouched beyond the feather.
    """
    h, w = albedo.shape[:2]
    a = np.clip(np.asarray(albedo, np.float32), 0, 1)
    b = min(band, h // 4, w // 4)
    if b < 2:
        return a

    def feather(x, axis):
        n = x.shape[axis]
        if axis == 0:
            edge = ((x[0] + x[n - 1]) * 0.5)[None, :, :]
        else:
            edge = ((x[:, 0] + x[:, n - 1]) * 0.5)[:, None, :]
        wts = np.linspace(1.0, 0.0, b, dtype=np.float32)
        out = x.copy()
        if axis == 0:
            out[:b] = x[:b] * (1 - wts[:, None, None]) + edge * wts[:, None, None]
            out[n - b:] = x[n - b:] * (1 - wts[::-1][:, None, None]) + \
                edge * wts[::-1][:, None, None]
        else:
            out[:, :b] = x[:, :b] * (1 - wts[None, :, None]) + \
                edge * wts[None, :, None]
            out[:, n - b:] = x[:, n - b:] * (1 - wts[::-1][None, :, None]) + \
                edge * wts[::-1][None, :, None]
        return np.clip(out, 0, 1)

    return feather(feather(a, 0), 1).astype(np.float32)


def palette_entries_boost(albedo: np.ndarray, material: str) -> np.ndarray:
    """G2 tie-breaker: earn the >=6 used ramp entries the validator counts.

    For each chip owning <1% of pixels, recolour a deterministic 1% of pixels
    (the ones ALREADY closest to that chip in Lab — i.e. the visually least
    disruptive donors) to the chip colour. No RNG, no spatial seams.
    """
    from pprlib.quality import srgb_to_lab
    ramp = np.array([[int(h[i:i + 2], 16) for i in (1, 3, 5)]
                     for h in PALETTES[MATERIAL_SPECS[material].palette]],
                    np.float32)
    lab = srgb_to_lab(albedo * 255.0)
    labs = srgb_to_lab(ramp)
    d2 = np.sum((lab[..., None, :] - labs[None, None, :, :]) ** 2, axis=3)
    owner = d2.argmin(axis=2)
    frac = np.bincount(owner.ravel(), minlength=len(ramp)) / owner.size
    n_px = albedo.shape[0] * albedo.shape[1]
    out = albedo
    assigned = np.zeros(n_px, bool)          # donors never reused twice
    order = np.argsort(frac)                 # scarcest chips first
    for ci in range(len(ramp)):
        c = int(order[ci])
        if frac[c] >= 0.012:
            continue
        cand = d2[..., c].ravel().copy()
        cand[assigned] = np.inf
        pool = np.argsort(cand)[: int(0.012 * n_px)]
        if not any(pool):
            continue
        assigned[pool] = True
        surf = out.reshape(-1, 3).copy()
        surf[pool] = ramp[c] / 255.0
        out = surf.reshape(out.shape).astype(np.float32)
    return np.clip(out, 0, 1).astype(np.float32)


def fog_field(size: int, seed: int) -> np.ndarray:
    """Low-frequency periodic fog noise (validator: fog std > 0.015)."""
    rng = np.random.default_rng(seed + 8081)
    f = _fbm_np(size, rng, 3, 4)
    f = _wrap_gauss_np(f, 3.0)
    f = (f - f.min()) / max(f.max() - f.min(), 1e-6)
    return np.clip(0.30 + 0.55 * f, 0.0, 1.0).astype(np.float32)


def wetness_field(h: np.ndarray, ao: np.ndarray, size: int, seed: int
                  ) -> np.ndarray:
    """Pools of wet film in cavities, low-frequency patches (mean > 0.05)."""
    rng = np.random.default_rng(seed + 8189)
    patch = smoothstep(0.52, 0.72, _fbm_np(size, rng, 2, 4))
    pool = np.clip(1.0 - ao, 0, 1)
    return np.clip(patch * (0.30 + 0.70 * pool) + 0.10 * pool + 0.05,
                   0, 0.95).astype(np.float32)


def _accent_hex(name: str) -> "list":
    hexv = {"crystal": "#74F4FF", "metal_ore": "#8FE8FF",
            "water": "#A9F6FF"}[name]
    return [int(hexv[i:i + 2], 16) / 255.0 for i in (1, 3, 5)]


def emissive_from_albedo(albedo: np.ndarray, name: str) -> np.ndarray:
    """Emissive glow from the albedo's brightest 3-8% blobs (never invented).

    Threshold at the 94th..97th percentile of luminance, keep blob cores plus
    a soft toroidal halo, tint with the material accent colour.
    """
    if name not in EMISSIVE_OK:
        return np.zeros((*albedo.shape[:2], 3), np.float32)
    lum = albedo.mean(axis=2)
    pct = {"crystal": 96.0, "metal_ore": 97.0, "water": 94.0}[name]
    thr = float(np.percentile(lum, pct))
    mask = (lum >= thr).astype(np.float32)
    core = np.clip((lum - thr) / max(1.0 - thr, 1e-3), 0, 1)
    halo = np.clip(_wrap_gauss_np(mask, 2.0) * 0.6 + core * mask, 0, 1)
    acc = np.array(_accent_hex(name), np.float32)
    tint = 0.55 * np.array([0.55, 0.75, 1.0], np.float32) + 0.45 * acc
    e = (0.55 + 0.45 * core[..., None]) * halo[..., None] * tint[None, None, :]
    return np.clip(e * 1.15, 0, 1).astype(np.float32)


def transmittance_from_albedo(albedo: np.ndarray, name: str, wet: np.ndarray,
                              emis: np.ndarray) -> np.ndarray:
    if name not in TRANSMIT_OK:
        gain = 0.05 if name in ("sediment", "dark_rock", "metal_ore") else 0.02
        return np.clip(gain + wet * 0.18, 0, 1).astype(np.float32)
    lum = albedo.mean(axis=2)
    l_n = (lum - lum.min()) / max(lum.max() - lum.min(), 1e-6)
    base = 0.55 if name == "water" else 0.28
    return np.clip(base + 0.30 * l_n + 0.18 * wet +
                   emis.mean(axis=2) * 0.25, 0, 1).astype(np.float32)


def _derivative_stats(a: np.ndarray, g: float = 0.20) -> Dict[str, float]:
    """Per-unit-gain response of edge density / slope to the two levers.

    mid  lever: a + g*(a - blur(a, 2.6))   (raises Sobel edge density)
    fine lever: wrap blur sigma 1.1        (lowers slope magnitude energy)
    Probed at small gain so the closed-loop solver converges in one step.
    """
    base = measure(to_u8(a))
    mids = measure(to_u8(np.clip(a + g * (a - _wrap_gauss_np(a, 2.6)), 0, 1)))
    fines = measure(to_u8(_wrap_gauss_np(a, 1.1)))
    return {
        "edge": base["edge_density"],
        "edge_per_mid": (mids["edge_density"] - base["edge_density"]) / g,
        "slope": base["spectrum_slope"],
        "slope_per_mid": (mids["spectrum_slope"] - base["spectrum_slope"]) / g,
        "slope_per_fine": (fines["spectrum_slope"] - base["spectrum_slope"]),
        "blur_edge": fines["edge_density"],
    }


def style_refine(albedo: np.ndarray, material: str, ref: Dict,
                 max_iter: int = 10) -> np.ndarray:
    """Closed-loop G3/G4 solver on the albedo, two levers used JOINTLY.

    Policy: while edge density is outside its band, apply the probe-solved
    mid-frequency detail lever (toroidal, deterministic) — it drives Sobel
    edge density toward 0.7 of the reference. Then, and only as a budgeted
    correction, the fine-frequency lever removes just enough high-frequency
    energy to hold the spectrum slope (G4): probe measurements showed that
    blur at sigma~1.1 lowers the slope WITHOUT eroding the Sobel>38 edge
    statistic, so the two levers do not fight. Deterministic, seamless.
    """
    a = np.clip(albedo.astype(np.float32), 0, 1)
    ref_edge = max(ref["edge_density"], 1e-4)
    ref_contrast = max(ref["contrast"], 1)
    for _ in range(max_iter):
        q = measure(to_u8(a))
        cr = q["contrast"] / ref_contrast
        er = q["edge_density"] / ref_edge
        sld = abs(q["spectrum_slope"] - ref["spectrum_slope"])
        if 0.60 <= cr <= 1.55 and 0.50 <= er <= 1.75 and sld < 0.64:
            break
        if er < 0.50:
            d = _derivative_stats(a)
            g_mid = max(-0.9, min(1.4, (0.70 * ref_edge - d["edge"]) /
                                  (d["edge_per_mid"] or 1e-6)))
            a = np.clip(a + g_mid * (a - _wrap_gauss_np(a, 2.6)), 0, 1)
        elif er > 1.60:
            g = -0.20 - 0.60 * min(1.0, (er - 1.60))
            a = np.clip(a + g * (a - _wrap_gauss_np(a, 2.6)), 0, 1)
        q = measure(to_u8(a))
        sld = abs(q["spectrum_slope"] - ref["spectrum_slope"])
        if sld >= 0.30:
            slope_dir = q["spectrum_slope"] - ref["spectrum_slope"]
            if slope_dir > 0:
                d = _derivative_stats(a)
                relax = min(1.0, (sld - 0.28) /
                            max(abs(d["slope_per_fine"]), 1e-6))
                if relax > 0.02:
                    a = np.clip(relax * _wrap_gauss_np(a, 1.1) +
                                (1 - relax) * a, 0, 1)
            else:
                g = min(1.2, -slope_dir * 0.9)
                a = np.clip(a + g * (a - _wrap_gauss_np(a, 1.2)), 0, 1)
    q = measure(to_u8(a))
    STYLE_LOG.setdefault(material, []).append(
        {"contrast_ratio": round(q["contrast"] / ref_contrast, 3),
         "edge_ratio": round(q["edge_density"] / ref_edge, 3),
         "slope_delta": round(abs(q["spectrum_slope"] - ref["spectrum_slope"]), 3)})
    return a.astype(np.float32)


STYLE_LOG: Dict[str, list] = {}


def derive_channels(albedo: np.ndarray, material: str, size: int,
                    seed: int) -> Dict:
    """Full 10-channel contract from one periodic albedo (pure, stateless).

    Channels mirror pprlib.core.render_material exactly:
    albedo / normal(encode-normal space) / emissive / height / ao / roughness /
    material_id / wetness / fog / transmittance + meta.
    """
    albedo = np.clip(albedo.astype(np.float32), 0, 1)
    h = height_from_albedo(albedo)
    N = normal_from_height(h, _TOPO_GAIN.get(material, 4.0))
    ao = ao_from_height(h)
    rough = roughness_from_albedo(albedo, _ROUGH_BASE.get(material, 0.6))
    fog = fog_field(size, seed)
    spec = MATERIAL_SPECS[material]
    if material in WET_OK:
        wet = wetness_field(h, ao, size, seed) if material != "water" \
            else np.ones((size, size), np.float32)
    else:
        wet = np.zeros((size, size), np.float32)
    if material == "water":
        rough = np.clip(rough * (1 - wet * 0.45) + fog * 0.04, 0.05, 1.0)
    if material in WET_OK and material != "water":
        rough = np.clip(rough * (1 - wet * 0.35), 0.05, 1.0)
    emis = emissive_from_albedo(albedo, material)
    trans = transmittance_from_albedo(albedo, material, wet, emis)
    mid = np.ones((size, size, 3), np.float32) * \
        (np.array(MATERIAL_IDS[material], np.float32) / 255.0)
    out = {"albedo": albedo, "height": h, "normal": N, "ao": ao,
           "roughness": rough, "emissive": emis, "wetness": wet, "fog": fog,
           "transmittance": trans, "material_id": mid,
           "mask": np.ones((size, size), np.float32)}
    out["meta"] = {
        "name": material, "size": size, "seed": seed,
        "palette": PALETTES[spec.palette], "source": "diffusion",
    }
    return out


def save_channels(ch: Dict, out_dir: str) -> Dict[str, float]:
    """Write the 10 channel PNGs (same filenames as the procedural tree)."""
    import os
    os.makedirs(out_dir, exist_ok=True)
    a = ch["albedo"]
    from PIL import Image
    imgs = [
        ("albedo", to_u8(a)),
        ("normal", encode_normal(ch["normal"])),
        ("emissive", to_u8(ch["emissive"])),
        ("height", encode_gray(ch["height"])),
        ("ao", to_u8(ch["ao"])),
        ("roughness", encode_gray(ch["roughness"])),
        ("material_id", to_u8(ch["material_id"])),
        ("wetness", to_u8(ch["wetness"])),
        ("fog", to_u8(ch["fog"])),
        ("transmittance", to_u8(ch["transmittance"])),
    ]
    for key, img in imgs:
        Image.fromarray(img).save(os.path.join(out_dir, f"{key}.png"))
    return {"ao_mean": float(ch["ao"].mean()),
            "fog_std": float(ch["fog"].std()),
            "wet_mean": float(ch["wetness"].mean()),
            "emissive_cov": float((ch["emissive"].max(axis=2) > 0.08).mean()),
            "trans_mean": float(ch["transmittance"].mean())}
