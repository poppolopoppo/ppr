"""pprdif.shading_inversion
===========================
Classical inverse rendering of a periodic height field from the pair
`(I, rho)` the stylized exporter already owns:

  * `I`   — the detailed pre-flatten source (what the material should look
            like once lit), 512 px or the shipped 128 px tile;
  * `rho` — the flat albedo that actually ships (`flatten_albedo(I)`).

The lit result is `rho * shade(N, l)`.  The correct normals are therefore the
ones for which relighting the flat albedo reproduces `I`; this module estimates
the per-material light and solves that inverse problem on the torus.  It is the
in-house, exact analogue of the "estimate" stage in current generate-and-
estimate material pipelines (Chord / HiMat / Teamwork), which we cannot train
here.

Design constraints: torch-free, deterministic, CPU-only, and strictly
periodic — every spatial operator is `np.roll`, FFT or a wrapped Gaussian, so
a solved height tiles seamlessly.

Solver outline (alternating, robust):

  1. target shading `t = highpass(log I_lum - log rho_lum)` at the flatten
     radius;
  2. fit light `l` (unit) by Huber-IRLS regression `t ~ b0 + n.l`;
  3. convert the fitted affine model back to a target dot product
     `s = (t - b0) / |l|` and correct the slopes along the light direction,
     keeping the current field's perpendicular component (Tikhonov prior);
  4. integrate the corrected slopes with a regularised periodic Poisson
     solve; repeat.

No masks, frequency bands or stamped geometry: structure appears wherever the
source shading places it.
"""
from __future__ import annotations

from dataclasses import dataclass
from typing import Optional, Tuple

import numpy as np

from pprlib.core import sobel_wrap

_TINY = 1e-8
# flatten_albedo removes blur radius 8 at 128; the equivalent radius at 512 is
# 32, so the default target high-pass matches whichever resolution is passed.
_DEFAULT_SIGMA = 6.0


@dataclass
class ShadingFit:
    """Result of fitting one light to the source shading."""

    corr: float
    light: Tuple[float, float, float]
    ambient: float
    gamma: float
    relight: np.ndarray
    target_dot: np.ndarray
    contrast: float = 0.0


def _wrap_gauss(img: np.ndarray, sigma: float) -> np.ndarray:
    from forge.diffusion.channels import _wrap_gauss_np
    return _wrap_gauss_np(np.asarray(img, np.float32), float(sigma))


def _lum(img: np.ndarray) -> np.ndarray:
    a = np.asarray(img, np.float32)
    if a.ndim == 3:
        a = (0.2126 * a[..., 0] + 0.7152 * a[..., 1] + 0.0722 * a[..., 2])
    return np.maximum(a, 1e-4).astype(np.float32)


def _unit_std(x: np.ndarray) -> np.ndarray:
    x = x - x.mean()
    return x / (x.std() + _TINY)


def normal_of(h: np.ndarray, strength: Optional[float] = None) -> np.ndarray:
    """Unit tangent-space normal `[-gx, -gy, 1]` from a periodic height.

    The default is the shipped convention for this tile size
    (`channels.normal_strength`), so the solver, the adoption gate and the
    encoder all describe the same physical surface. Explicit strengths
    remain available for synthetics and tests.
    """
    h = np.asarray(h, np.float32)
    if strength is None:
        from forge.diffusion.channels import normal_strength
        strength = normal_strength(h.shape[0])
    gx, gy = sobel_wrap(h)
    s = float(strength) / 4.0
    n = np.stack([-gx * s, -gy * s, np.ones_like(gx)], axis=-1)
    n /= np.linalg.norm(n, axis=-1, keepdims=True) + _TINY
    return n.astype(np.float32)


def _shading_target(I_lum: np.ndarray, rho_lum: np.ndarray,
                    sigma: float = _DEFAULT_SIGMA) -> np.ndarray:
    """High-passed linear shading ratio, unit variance.

    The forward model is `I = rho * shade` with `shade = a + (1-a) n.l`
    (Lambertian), so the ratio is linear in `n.l`; the high-pass removes the
    broad illumination/albedo level at the flatten radius.  Unit variance is
    harmless because the light fit absorbs the scale.
    """
    ratio = I_lum / np.maximum(rho_lum, 1e-4)
    t = ratio - _wrap_gauss(ratio, sigma)
    return _unit_std(t).astype(np.float32)


def _proxy_normal(I_lum: np.ndarray, sigma: float) -> np.ndarray:
    """Initial normal when the caller has no current height: the source's own
    high-passed luminance interpreted as relief."""
    log_i = np.log(np.maximum(I_lum, 1e-4))
    h = _unit_std(_wrap_gauss(log_i, 1.2) - _wrap_gauss(log_i, sigma))
    return normal_of(h)


def _huber_irls(X: np.ndarray, y: np.ndarray, iters: int = 8,
                c: float = 1.345) -> np.ndarray:
    """Weighted least squares with Huber weights; deterministic."""
    w = np.ones_like(y)
    coef = np.zeros(X.shape[1], np.float64)
    for _ in range(max(1, iters)):
        sw = np.sqrt(w)
        coef, *_ = np.linalg.lstsq(X * sw[:, None], y * sw, rcond=None)
        r = y - X @ coef
        mad = np.median(np.abs(r - np.median(r)))
        scale = max(1.4826 * float(mad), 1e-6)
        z = np.abs(r) / (c * scale)
        w = np.clip(np.where(z <= 1.0, 1.0, 1.0 / np.maximum(z, _TINY)),
                    1e-3, 1.0)
    return coef


def fit_shading(I_lum: np.ndarray, rho_lum: np.ndarray,
                n: Optional[np.ndarray] = None,
                sigma: float = _DEFAULT_SIGMA,
                huber_iters: int = 8) -> ShadingFit:
    """Fit a light to the source shading, optionally using a normal field.

    Model: `t ~ b0 + n . l`.  `target_dot` is the implied per-pixel `n . l`
    target `(t - b0) / |l|`, which preserves the absolute shading level and is
    what the height solver consumes.  With `n=None` a luminance proxy is used,
    so the function still answers the interface from the design doc.
    """
    I_l = _lum(I_lum)
    r_l = _lum(rho_lum)
    t = _shading_target(I_l, r_l, sigma)
    if n is None:
        n = _proxy_normal(I_l, sigma)
    n = np.asarray(n, np.float32)[..., :3]
    X = np.concatenate([np.ones((*t.shape, 1), np.float32), n], axis=-1)
    Xf = X.reshape(-1, 4).astype(np.float64)
    yf = t.reshape(-1).astype(np.float64)
    if Xf.shape[0] > 200_000:
        step = int(np.ceil(Xf.shape[0] / 200_000.0))
        Xf, yf = Xf[::step], yf[::step]
    coef = _huber_irls(Xf, yf, huber_iters)
    b0 = float(coef[0])
    lv = coef[1:4].astype(np.float32)
    lm = float(np.linalg.norm(lv))
    if lm < 1e-4:
        lv = np.array([0.0, 0.0, 1.0], np.float32)
        lm = 1.0
    light = lv / lm
    pred = b0 + n @ lv
    corr = float(np.corrcoef(pred.reshape(-1), t.reshape(-1))[0, 1])
    if not np.isfinite(corr):
        corr = 0.0
    target_dot = ((t - b0) / max(lm, 1e-4)).astype(np.float32)
    return ShadingFit(corr=corr, light=tuple(float(v) for v in light),
                      ambient=b0, gamma=1.0, relight=pred.astype(np.float32),
                      target_dot=target_dot, contrast=lm)


def _poisson(p: np.ndarray, q: np.ndarray,
             reg: float = 0.05) -> np.ndarray:
    """Periodic least-squares integration of slopes `(p, q)`.

    Solves `min ||grad h - (p,q)||^2 + reg ||lap h||^2` on the torus.
    """
    hgt, wid = p.shape
    fx = np.fft.fftfreq(wid)[None, :]
    fy = np.fft.fftfreq(hgt)[:, None]
    ph = np.fft.fft2(p.astype(np.float64))
    qh = np.fft.fft2(q.astype(np.float64))
    div = 1j * 2.0 * np.pi * (fx * ph + fy * qh)
    f2 = fx * fx + fy * fy
    den = (2.0 * np.pi) ** 2 * f2 + reg * (2.0 * np.pi) ** 4 * f2 * f2
    hh = -div / (den + 1e-12)
    hh[0, 0] = 0.0
    return np.real(np.fft.ifft2(hh)).astype(np.float32)


def solve_height(I: np.ndarray, rho: np.ndarray,
                 h_init: Optional[np.ndarray] = None,
                 iters: int = 4, lam: float = 0.18,
                 smooth: float = 0.8, max_slope: float = 3.0,
                 poisson_reg: float = 0.05,
                 sigma: float = _DEFAULT_SIGMA,
                 prior: Optional[np.ndarray] = None) -> np.ndarray:
    """Recover a periodic height whose relighting reproduces `I`.

    `iters` is the number of alternating light/slope passes.  `lam` is the
    trust-region weight of the slope correction (larger = follow the current
    field more), `smooth` is a wrapped Gaussian applied to the corrected
    slopes, `max_slope` caps tan(slope), and `poisson_reg` regularises the
    integration.  All defaults are shared across materials.

    `prior` is an optional height whose slopes supply the structure in the
    direction perpendicular to the light (a 2-D shape prior); without it the
    current field supplies that component, which is the conservative choice.
    """
    from forge.diffusion.channels import normal_strength

    I_l = _lum(I)
    r_l = _lum(rho)
    t = _shading_target(I_l, r_l, sigma)
    # the slope convention `normal_of` uses at this resolution: the fit, the
    # Gauss-Newton step and the integration must all be in this space, or
    # the fit sees one slope scale and the update solves for another.
    s = normal_strength(h_init.shape[0] if h_init is not None else I.shape[0]) \
        / 4.0

    if h_init is None:
        h = _unit_std(_wrap_gauss(np.log(I_l), 1.2)
                      - _wrap_gauss(np.log(I_l), sigma))
    else:
        h = np.asarray(h_init, np.float32).copy()
        h = h - h.mean()

    for _ in range(max(1, int(iters))):
        n = normal_of(h)
        fit = fit_shading(I_l, r_l, n=n, sigma=sigma)
        s_t = fit.target_dot
        lx, ly, lz = fit.light
        if prior is None:
            cp, cq = sobel_wrap(h)
        else:
            cp, cq = sobel_wrap(np.asarray(prior, np.float32))
        # scaled slopes: exactly the quantities inside `normal_of`'s normal
        cp = cp * s
        cq = cq * s
        a2 = lx * lx + ly * ly
        # exact normalisation uses the current slope magnitude; solving the
        # linearised equation with it is a Gauss-Newton step.
        norm_s = np.sqrt(1.0 + cp * cp + cq * cq)
        b = lz - s_t * norm_s
        e = lx * cp + ly * cq - b
        den = a2 + lam
        p = cp - e * lx / den
        q = cq - e * ly / den
        p = np.clip(p, -max_slope, max_slope)
        q = np.clip(q, -max_slope, max_slope)
        if smooth > 0:
            p = _wrap_gauss(p, smooth)
            q = _wrap_gauss(q, smooth)
        # back to raw height gradients for the integration
        h = _poisson(p / s, q / s, poisson_reg)
        h = h - h.mean()
    return h.astype(np.float32)


def relight_corr(h: np.ndarray, I: np.ndarray, rho: np.ndarray,
                 sigma: float = _DEFAULT_SIGMA) -> float:
    """How well this height can relight the flat albedo into the source."""
    fit = fit_shading(_lum(I), _lum(rho), n=normal_of(h), sigma=sigma)
    return float(fit.corr)


def normal_magnitude(h: np.ndarray) -> float:
    """Mean |n.xy| of the shipped normal convention (useful for gating)."""
    n = normal_of(h)
    return float(np.hypot(n[..., 0], n[..., 1]).mean())


def scale_to_mag(h: np.ndarray, target: float) -> np.ndarray:
    """Rescale a height so its mean |n.xy| equals `target` (iterative because
    the unit-length normal saturates through tan geometry)."""
    out = np.asarray(h, np.float32) - float(np.mean(h))
    target = max(float(target), 1e-4)
    for _ in range(5):
        m = normal_magnitude(out)
        if m < 1e-7:
            break
        out = out * (target / m)
    return out.astype(np.float32)


def hp_prior(I: np.ndarray, rho: np.ndarray, target_mag: float,
             sigma: float = 3.0) -> np.ndarray:
    """2-D shape prior from the shading removed by flattening.

    `log(I) - log(rho)` is the illumination the flat albedo no longer bakes
    in; its high-pass gradient is the structure the source depicts, including
    the per-shard gradients a single global light cannot represent.  Scaled
    to a requested normal magnitude so the solver can use it as the
    perpendicular (integrable) component.
    """
    lr = (np.log(np.maximum(_lum(I), 1e-4))
          - np.log(np.maximum(_lum(rho), 1e-4)))
    hp = lr - _wrap_gauss(lr, sigma)
    return scale_to_mag(hp, target_mag)
