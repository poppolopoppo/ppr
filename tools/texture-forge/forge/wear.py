"""Periodic scratches, dust, chips, and pits."""

from __future__ import annotations

from typing import Dict

import numpy as np

from .structure import FAMILY_OF, GASES, h32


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
    from forge.diffusion.channels import _wrap_gauss_np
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
    from forge.diffusion.channels import _wrap_gauss_np, _lum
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
    if name in GASES or name in ("snow", "ice"):
        return alb

    from forge.diffusion.channels import _wrap_gauss_np
    fam = FAMILY_OF.get(name, "sediment")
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
