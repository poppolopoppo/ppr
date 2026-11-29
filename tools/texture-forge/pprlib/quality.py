"""Shared, measurable quality metrics for the PPR generator + validator."""
from __future__ import annotations

import json
import os
from typing import Dict, Tuple

import cv2
import numpy as np

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def load_spec(path: str = None) -> Dict:
    path = path or os.path.join(HERE, "reference_spec.json")
    with open(path) as fh:
        return json.load(fh)


def srgb_to_lab(rgb: np.ndarray) -> np.ndarray:
    c = np.asarray(rgb, np.float32) / 255.0
    c = np.where(c > 0.04045, ((c + 0.055) / 1.055) ** 2.4, c / 12.92)
    m = np.array([[0.4124, 0.3576, 0.1805],
                  [0.2126, 0.7152, 0.0722],
                  [0.0193, 0.1192, 0.9505]], np.float32)
    xyz = c @ m.T
    xyz /= np.array([0.95047, 1.0, 1.08883], np.float32)
    f = np.where(xyz > 0.008856, np.cbrt(xyz), 7.787 * xyz + 16 / 116)
    return np.stack([116 * f[..., 1] - 16,
                     500 * (f[..., 0] - f[..., 1]),
                     200 * (f[..., 1] - f[..., 2])], -1)


def palette_report(rgb: np.ndarray, hex_palette) -> Tuple[float, int]:
    pal = np.array([[int(h[i:i + 2], 16) for i in (1, 3, 5)] for h in hex_palette],
                   np.float32)
    pix = rgb.reshape(-1, 3)[::7].astype(np.float32)
    lab = srgb_to_lab(pix)
    plab = srgb_to_lab(pal)
    d = np.sqrt(((lab[:, None, :] - plab[None, :, :]) ** 2).sum(-1))
    nearest = d.min(axis=1)
    frac = float((nearest < 22).mean())
    # usage: how many ramp entries own >=1% of pixels
    owner = d.argmin(axis=1)
    counts = np.bincount(owner, minlength=len(pal)).astype(np.float64) / len(owner)
    used = int((counts >= 0.01).sum())
    return frac, used


def spectrum_slope(gray: np.ndarray) -> float:
    g = gray.astype(np.float32) / 255.0
    g -= g.mean()
    h, w = g.shape
    win = np.outer(np.hanning(h), np.hanning(w)).astype(np.float32)
    f = np.fft.fftshift(np.abs(np.fft.fft2(g * win)) ** 2)
    cy, cx = h // 2, w // 2
    yy, xx = np.ogrid[:h, :w]
    r = np.sqrt((yy - cy) ** 2 + (xx - cx) ** 2).astype(np.int32)
    nb = min(h, w) // 2
    radial = np.bincount(r.ravel(), f.ravel(), minlength=nb + 1)[:nb + 1]
    counts = np.bincount(r.ravel(), minlength=nb + 1)[:nb + 1]
    radial = radial / np.maximum(counts, 1)
    lo, hi = 4, max(8, nb // 2)
    fr = np.arange(lo, hi)
    slope = np.polyfit(np.log(fr), np.log(np.maximum(radial[lo:hi], 1e-12)), 1)[0]
    return float(slope)


def measure(rgb: np.ndarray) -> Dict:
    gray = cv2.cvtColor(rgb, cv2.COLOR_RGB2GRAY)
    lum = gray.astype(np.float32)
    p = np.percentile(lum, [5, 50, 95])
    gx = cv2.Sobel(gray, cv2.CV_32F, 1, 0, ksize=3)
    gy = cv2.Sobel(gray, cv2.CV_32F, 0, 1, ksize=3)
    mag = np.sqrt(gx * gx + gy * gy)
    edge = float((mag > 38).mean())
    return {
        "contrast": float(p[2] - p[0]),
        "mean": float(lum.mean()),
        "edge_density": edge,
        "spectrum_slope": spectrum_slope(gray),
        "highlight_coverage": float((lum > np.percentile(lum, 92)).mean()),
        "shadow_coverage": float((lum < np.percentile(lum, 22)).mean()),
    }


def style_score(m: Dict, ref: Dict) -> float:
    """Lower is better. Log-ratio keeps brightness/contrast balanced."""
    c = abs(np.log((m["contrast"] + 4) / (ref["contrast"] + 4)))
    e = abs(np.log((m["edge_density"] + 0.01) / (ref["edge_density"] + 0.01)))
    s = abs(m["spectrum_slope"] - ref["spectrum_slope"]) / 1.2
    b = abs(m["mean"] - ref["mean"]) / 90.0
    return float(c * 1.1 + e * 0.8 + s * 0.7 + b * 1.2)


def autocorr_peak(gray: np.ndarray, lag: int) -> float:
    g = gray.astype(np.float32)
    g -= g.mean()
    denom = float(np.sqrt((g * g).sum())) + 1e-6
    best = 0.0
    for dy, dx in ((0, lag), (lag, 0), (lag, lag), (0, 2 * lag),
                   (2 * lag, 0)):
        if dy >= g.shape[0] or dx >= g.shape[1]:
            continue
        a = g[:g.shape[0] - dy, :g.shape[1] - dx]
        b = g[dy:, dx:]
        v = float((a * b).sum() / (np.sqrt((a * a).sum() * (b * b).sum()) + 1e-6))
        best = max(best, v)
    return best
