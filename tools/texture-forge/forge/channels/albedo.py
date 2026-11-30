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


def background_rgba(rgb: np.ndarray, stencil: Path, luminance: tuple[float, ...]) -> np.ndarray:
    """Relight fresh RGB to the tracked luminance distribution and attach the exact alpha."""
    from forge.diffusion.channels import _seam_blend, _wrap_gauss_np

    with Image.open(stencil) as image:
        if image.mode != "L" or image.size != (512, 512):
            raise ValueError(f"{stencil}: expected a 512×512 grayscale alpha stencil")
        alpha = np.asarray(image)

    if rgb.shape != (512, 512, 3):
        raise ValueError(f"{stencil}: expected 512×512 generated RGB")
    target = np.asarray(luminance, dtype=np.float32)
    if target.shape != (7,) or not np.all((0 <= target) & (target <= 1)) or np.any(np.diff(target) < 0):
        raise ValueError(f"{stencil}: expected seven ordered, normalized luminance percentiles")

    current = gray(rgb)
    quantiles = [5, 10, 25, 50, 75, 90, 95]
    lut = np.interp(np.linspace(0, 1, 256), np.percentile(current, quantiles), target)
    mapped = lut[np.clip((current * 255).astype(np.int32), 0, 255)]
    lit = np.clip(rgb * (mapped / np.maximum(current, 1e-3))[..., None], 0, 1)
    lit = _seam_blend(lit, band=24)
    lit = _wrap_gauss_np(lit, 1.0) * 0.25 + lit * 0.75
    return np.dstack(((lit * 255).astype(np.uint8), alpha))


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
