"""Synthetic ground-truth tests for pprdif.shading_inversion.

Runs without pytest: `.venv/bin/python tests/test_shading_inversion.py`.
The solver must recover a toroidal height from a single known-ly lit image
and be invariant to a periodic roll of the inputs.
"""
import os
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))

from pprlib.core import sobel_wrap
from forge.diffusion.channels import _wrap_gauss_np
from forge.diffusion.shading_inversion import (
    fit_shading, hp_prior, normal_magnitude, normal_of, relight_corr,
    scale_to_mag, solve_height,
)


def unit_std(x: np.ndarray) -> np.ndarray:
    x = x - x.mean()
    return x / (x.std() + 1e-8)

N = 96
TRUE_LIGHT = np.array([0.45, 0.35, 0.82], np.float32)
TRUE_LIGHT /= np.linalg.norm(TRUE_LIGHT)
AMBIENT = 0.18


def true_height() -> np.ndarray:
    y, x = np.mgrid[0:N, 0:N].astype(np.float32)
    th = 2.0 * np.pi / N
    h = (0.55 * np.sin(th * (2 * x + 1 * y))
         + 0.32 * np.sin(th * (3 * x - 2 * y) + 0.7)
         + 0.20 * np.sin(th * (5 * x + 3 * y) + 1.3)
         + 0.12 * np.sin(th * (7 * x - 4 * y) + 2.1))
    return h.astype(np.float32)


def forward(h: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
    # the synthetic light model must use the SHIPPED normal convention
    # (`normal_strength`), or the solver is asked to explain shading that
    # was generated under a different slope scale.
    from forge.diffusion.channels import normal_strength
    s = normal_strength(h.shape[0]) / 4.0
    gx, gy = sobel_wrap(h)
    n = np.stack([-gx * s, -gy * s, np.ones_like(gx)], -1)
    n /= np.linalg.norm(n, axis=-1, keepdims=True) + 1e-8
    ndl = np.clip((n * TRUE_LIGHT).sum(-1), 0.0, 1.0)
    return AMBIENT + (1.0 - AMBIENT) * ndl, n


def build_case():
    h_true = true_height()
    shade, _ = forward(h_true)
    rho_l = np.full((N, N), 0.55, np.float32)
    I_l = np.clip(rho_l * shade, 1e-4, 1.0)
    I = np.repeat(I_l[..., None], 3, -1)
    rho = np.repeat(rho_l[..., None], 3, -1)
    # coarse prior: the broad shape is known (as v6 provides in production),
    # the fine relief is what the solver has to recover.
    h0 = unit_std(_wrap_gauss_np(h_true, 4.0))
    return I, rho, I_l, rho_l, h_true, h0


def test_synthetic_recovery() -> None:
    I, rho, I_l, rho_l, h_true, h0 = build_case()
    h = solve_height(I, rho, h0)
    corr = relight_corr(h, I, rho)
    assert corr > 0.95, f"relight corr {corr:.4f} <= 0.95"

    fit = fit_shading(I_l, rho_l, normal_of(h))
    cos = float(np.dot(fit.light, TRUE_LIGHT))
    assert cos > 0.9, f"light cosine {cos:.4f} <= 0.9"


def test_roll_invariance() -> None:
    I, rho, _, _, _, h0 = build_case()
    shift = 7
    h = solve_height(I, rho, h0)
    h2 = solve_height(np.roll(I, shift, 1), np.roll(rho, shift, 1),
                      np.roll(h0, shift, 1))
    a = unit_std(np.roll(h, shift, 1))
    b = unit_std(h2)
    d = float(np.abs(a - b).mean())
    assert d < 1e-2, f"roll mean |delta| {d:.5f} >= 1e-2"


def test_hp_prior_magnitude() -> None:
    I, rho, _, _, _, _ = build_case()
    p = hp_prior(I, rho, 0.30)
    assert abs(normal_magnitude(p) - 0.30) < 0.01
    assert np.isfinite(p).all()
    q = scale_to_mag(p, 0.12)
    assert abs(normal_magnitude(q) - 0.12) < 0.01


def main() -> int:
    test_synthetic_recovery()
    test_roll_invariance()
    test_hp_prior_magnitude()
    print("PASS test_shading_inversion")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
