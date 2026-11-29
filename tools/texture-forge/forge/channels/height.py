"""Shared height field and shading-inversion recipe."""

from __future__ import annotations

from typing import TYPE_CHECKING, Dict, Optional, Tuple

import numpy as np

from ..color import gray
from ..structure import FAMILY_OF, GASES
from ..veins import SIGNATURE
from .albedo import scalar_u8

if TYPE_CHECKING:
    from . import PlaneContext


PHASE1 = set(SIGNATURE) | {"salt"}


ADOPTED_V10 = set(SIGNATURE) | {"salt", "ash", "basalt", "bedrock", "copper",
                                "dirt", "gypsum", "pumice", "shale"}


LOWMID_SIGMA = 8.0


NO_RELIEF = set(GASES) | {n for n, f in FAMILY_OF.items()
                          if f == "water"}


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
    from forge.diffusion.shading_inversion import normal_magnitude, scale_to_mag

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
    from forge.diffusion.shading_inversion import (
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
    return out, info


def height_data(alb: np.ndarray, h: Optional[np.ndarray] = None
                ) -> np.ndarray:
    """Height field in [0,1] linear (the G5/G6-closing chain)."""
    from forge.diffusion.channels import height_from_albedo
    if h is None:
        h = height_from_albedo(alb)
    return ((h - h.min()) / max(h.max() - h.min(), 1e-6)
            ).astype(np.float32)


def render(ctx: PlaneContext) -> np.ndarray:
    return scalar_u8(height_data(ctx.albedo, ctx.height), ctx.size)
