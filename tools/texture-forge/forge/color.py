"""Color conversion and recipe tinting."""

from __future__ import annotations

from typing import List, Optional, Tuple

import numpy as np

from .structure import h32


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
    from forge.diffusion.channels import _lum, _seam_blend, _wrap_gauss_np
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

def gray(rgb: np.ndarray) -> np.ndarray:
    """Luminance in [0,1], robust to float or uint8 input."""
    rgb = np.asarray(rgb, np.float32)
    if rgb.max() > 2.0:
        rgb = rgb / 255.0
    return (0.2126 * rgb[..., 0] + 0.7152 * rgb[..., 1] +
            0.0722 * rgb[..., 2]).clip(0, 1)
