"""Albedo finishing and structure-backed colour."""

from __future__ import annotations

from pathlib import Path
from typing import TYPE_CHECKING

import numpy as np
from PIL import Image

from ..color import gray

if TYPE_CHECKING:
    from . import PlaneContext


def _wrap_resize(img_u8: np.ndarray, size: int,
                 resample: Image.Resampling = Image.Resampling.LANCZOS
                 ) -> np.ndarray:
    """Resample whose kernel sees the pixels across the wrap cut.

    Tiling the source 3×3 and cropping the centre tile gives the kernel the
    wrapped neighbours it would sample at the border of one tile; resizing a
    single tile instead clamps the kernel and leaves an edge join behind.
    `resample` selects the kernel: Lanczos for the downscales, bicubic for the
    authored-base enlargement.
    """
    if img_u8.shape[0] == size and img_u8.shape[1] == size:
        return img_u8

    tiled = np.tile(img_u8, (3, 3, *([1] * (img_u8.ndim - 2))))
    resized = Image.fromarray(tiled).resize(
        (3 * size, 3 * size), resample)
    return np.asarray(resized)[size:2 * size, size:2 * size].copy()


def wrap_shrink(img_u8: np.ndarray, size: int) -> np.ndarray:
    """Downscale uint8 images with wrap safety: INTER_AREA at exact integer
    factors is a box mean, which preserves toroidal continuity (LANCZOS
    ringing amplifies residual seams at the borders)."""
    import cv2
    if img_u8.shape[0] % size == 0 and img_u8.shape[0] != size:
        return cv2.resize(img_u8, (size, size),
                          interpolation=cv2.INTER_AREA)
    return _wrap_resize(img_u8, size)


def flatten_albedo(img: np.ndarray, strength: float = 0.40,
                   sigma_low: float = 8.0) -> np.ndarray:
    """Remove baked illumination from the shipped albedo tile.

    Albedo is base colour only; lighting is reconstructed in realtime from
    normal / AO / roughness / etc. The diffusion anchors bake a broad
    illumination gradient plus per-pebble shading into luminance, which
    reads as high-frequency noise once minified. Homomorphic-high-pass the
    log luminance with a periodic blur to drop the low-frequency light
    field, then keep only `strength` of the remaining luminance detail
    around the tile median; chromaticity is preserved exactly. The full
    relief stays in the detailed source used for the normal/AO/height
    channels.
    """
    from forge.diffusion.channels import _wrap_gauss_np
    a = np.clip(img, 0, 1).astype(np.float32)
    l = np.maximum(0.2126 * a[..., 0] + 0.7152 * a[..., 1]
                   + 0.0722 * a[..., 2], 1e-4)
    detail = np.log(l) - _wrap_gauss_np(np.log(l), sigma_low)
    target = np.clip(float(np.median(l)) * np.exp(strength * detail), 0, 1)
    return np.clip(a * (target / l)[..., None], 0, 1).astype(np.float32)


def scalar_u8(g: np.ndarray, size: int) -> np.ndarray:
    g3 = np.clip(g, 0, 1).astype(np.float32)[..., None]
    rr = (g3[..., 0] * 255).astype(np.uint8)
    return wrap_shrink(rr, size)


def flatten_tile(albedo: np.ndarray, size: int) -> tuple[np.ndarray, np.ndarray]:
    detail = _wrap_resize(
        (np.clip(albedo, 0, 1) * 255).astype(np.uint8), size
    ).astype(np.float32) / 255
    return detail, flatten_albedo(detail)


def render(ctx: PlaneContext) -> np.ndarray:
    flattened = ctx.flat_albedo
    if flattened is None:
        _, flattened = flatten_tile(ctx.albedo, ctx.size)
    return (np.clip(flattened, 0, 1) * 255).astype(np.uint8)


BACKGROUND_QUANTILES = (5, 10, 25, 50, 75, 90, 95)
BACKGROUND_FEATHER_BAND = 24
# Below this p1..p99 spread the authored curve would stretch quantization
# noise into apparent relief (a 16-40 code span over a 5-code-wide draw).
BACKGROUND_MIN_SPREAD = 0.02
# Authored output bound for the unlit backdrop, in 8-bit sRGB codes. Tails may
# extrapolate beyond the p5/p95 anchors but must stay inside this range: a
# brighter or darker texel would leave the range the lighting contract was
# designed around.
BACKGROUND_MIN_CODE = 112
BACKGROUND_MAX_CODE = 184


def _tail_slope(anchors: np.ndarray, codes: np.ndarray, *, from_start: bool) -> float:
    """Slope of the nearest segment with a real input span."""
    diffs = np.diff(anchors)
    steps = np.diff(codes)
    order = range(len(diffs)) if from_start else range(len(diffs) - 1, -1, -1)
    for index in order:
        if diffs[index] > 1e-6:
            return float(steps[index] / diffs[index])
    return 0.0


def _map_shape_to_codes(field: np.ndarray, anchors: np.ndarray,
                        codes: np.ndarray) -> np.ndarray:
    """Monotone percentile map that extrapolates the tails.

    The seven authored quantiles pin the middle of the distribution; values
    outside them follow the nearest segment's slope instead of clamping to a
    plateau, so the outer five percent keep their relief.
    """
    anchors = np.asarray(anchors, np.float64)
    codes = np.asarray(codes, np.float64)
    mapped = np.interp(field, anchors, codes)

    low = field < anchors[0]
    if low.any():
        mapped[low] = codes[0] + (field[low] - anchors[0]) * _tail_slope(
            anchors, codes, from_start=True)
    high = field > anchors[-1]
    if high.any():
        mapped[high] = codes[-1] + (field[high] - anchors[-1]) * _tail_slope(
            anchors, codes, from_start=False)
    return mapped


def background_rgba(rgb: np.ndarray, stencil: Path, luminance: tuple[float, ...],
                    *, size: int, feather: bool = False) -> np.ndarray:
    """Turn a generated draw into one authored grayscale shape field.

    The diffusion RGB supplies only shape: its luminance becomes one scalar
    value written to all three channels, so the source is exactly grayscale
    and cannot carry a colour cast. The value is mapped monotonically onto the
    authored seven-percentile curve, the alpha stencil is attached unchanged,
    and a nearly constant draw is rejected rather than stretched into relief.
    A stencil authored at another extent is resampled through its wrapped
    neighbours, never clamped at the tile edge. `feather` is the pilot control
    that restores the old 24 px edge feather; production runs without it.
    """
    from forge.diffusion.channels import _seam_blend, _wrap_gauss_np

    with Image.open(stencil) as image:
        if image.mode != "L":
            raise ValueError(f"{stencil}: expected a grayscale alpha stencil")
        alpha = np.asarray(image)
    if alpha.ndim != 2 or alpha.shape[0] != alpha.shape[1]:
        raise ValueError(f"{stencil}: expected a square grayscale alpha stencil")
    if alpha.shape != (size, size):
        if alpha.shape != (512, 512):
            raise ValueError(f"{stencil}: expected a {size}×{size} or 512×512 grayscale alpha stencil")
        alpha = _wrap_resize(alpha, size, Image.Resampling.BICUBIC)

    if rgb.shape != (size, size, 3):
        raise ValueError(f"{stencil}: expected {size}×{size} generated RGB, got {rgb.shape}")
    target = np.asarray(luminance, dtype=np.float32)
    if target.shape != (7,) or not np.all((0 <= target) & (target <= 1)) or np.any(np.diff(target) < 0):
        raise ValueError(f"{stencil}: expected seven ordered, normalized luminance percentiles")

    field = gray(rgb).astype(np.float64)
    spread = float(np.percentile(field, 99) - np.percentile(field, 1))
    if not np.isfinite(spread) or spread < BACKGROUND_MIN_SPREAD:
        raise ValueError(
            f"{stencil}: generated draw is nearly constant (p1..p99 spread "
            f"{spread:.4f} < {BACKGROUND_MIN_SPREAD}); mapping it would "
            "stretch noise into apparent relief")

    anchors = np.percentile(field, BACKGROUND_QUANTILES)
    value = _map_shape_to_codes(field, anchors, target.astype(np.float64) * 255.0)

    if feather:
        stacked = np.repeat(value[..., None], 3, axis=-1) / 255.0
        value = _seam_blend(stacked, band=BACKGROUND_FEATHER_BAND)[..., 0] * 255.0
    value = _wrap_gauss_np(value, 1.0) * 0.25 + value * 0.75

    value = np.clip(np.rint(value), BACKGROUND_MIN_CODE, BACKGROUND_MAX_CODE).astype(np.uint8)
    return np.dstack((value, value, value, alpha))


def derive_background_stencil(field: np.ndarray, *, coverage: float, level: int) -> np.ndarray:
    """Cut a two-level coverage stencil from one generated structure field.

    The threshold is the field quantile that leaves `coverage` of the texels at
    or above it, so the layer keeps its authored area while the silhouette
    follows the generated geology. The result is exactly `{0, level}`.
    """
    values = np.asarray(field)
    if values.ndim != 2 or values.size == 0:
        raise ValueError("background stencil field must be a non-empty 2D array")
    if not np.isfinite(values).all():
        raise ValueError("background stencil field must be finite")
    if not 0.0 < coverage <= 1.0:
        raise ValueError(f"background stencil coverage must be in (0, 1], got {coverage}")
    if not 0 <= level <= 255:
        raise ValueError(f"background stencil level must be in [0, 255], got {level}")

    threshold = np.quantile(values, 1.0 - coverage)
    above = values > threshold
    stencil = np.where(above, np.uint8(level), np.uint8(0))
    # 8-bit fields repeat the threshold value, so the strict mask can fall short
    # of the requested area; fill the tied texels deterministically in raster
    # order to hit the exact count.
    target = int(round(coverage * values.size))
    deficit = target - int(np.count_nonzero(above))
    if deficit > 0:
        tied = np.flatnonzero((values == threshold).reshape(-1))
        stencil.reshape(-1)[tied[:deficit]] = np.uint8(level)
    return stencil


def showcase_colour(path: Path) -> np.ndarray:
    from forge.diffusion.channels import _seam_blend

    with Image.open(path) as image:
        rgba = np.asarray(image.convert("RGBA"))

    rgb = rgba[..., :3].astype(np.float32) / 255
    mean = rgb.reshape(-1, 3).mean(0)
    rgb = np.clip(rgb * (0.92 / max(mean.mean(), 0.05)), 0, 1)
    return np.dstack(((_seam_blend(rgb, band=0) * 255).astype(np.uint8), rgba[..., 3]))


def lab_white() -> np.ndarray:
    return np.full((4, 4, 3), 255, dtype=np.uint8)
