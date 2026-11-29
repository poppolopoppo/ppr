"""RGB emission for authored emissive classes and mineral regions."""

from __future__ import annotations

from typing import TYPE_CHECKING, Dict, Optional

import numpy as np

from ..color import hex_mean
from ..gems import GEM_SET
from ..veins import GLOW_METALS
from .albedo import wrap_shrink
from .height import _mineral_footprint

if TYPE_CHECKING:
    from . import PlaneContext


EMISSIVE_CLASS: Dict[str, float] = {
    "magma": 3.0, "water": 1.0, "polluted_water": 0.55, "brine": 0.4,
    "crystal": 0.85, "diamond": 0.7, "ruby": 0.6, "emerald": 0.6,
    "clear_quartz": 0.5, "fluorite": 0.5, "azurite": 0.5, "glass": 0.25,
    "crude_oil": 0.12,
}


def emissive_data(albedo: np.ndarray, name: str, target_hex: str,
                  mineral_mask: Optional[np.ndarray] = None
                  ) -> np.ndarray:
    """Mineral-region ore glow; other materials use their luminance class."""
    from forge.diffusion.channels import _wrap_gauss_np
    weight = EMISSIVE_CLASS.get(name, 0.0 if name not in GLOW_METALS else 0.35)
    if weight <= 0.0:
        return None
    from forge.diffusion.channels import _lum
    lum = _lum(albedo)
    if name in GLOW_METALS:
        if mineral_mask is None:
            mineral_mask = _mineral_footprint(albedo, albedo)
        # Emission follows the mineral, including dark veins, rather than
        # selecting unrelated bright rock flecks by luminance percentile.
        return np.clip(albedo * mineral_mask[..., None] * 0.85, 0, 1)
    if name in GEM_SET:
        if mineral_mask is None:
            return None
        # the emission belongs to the crystal, not to the rock around it:
        # the painted facets already carry the gem's colour
        return np.clip(albedo * mineral_mask[..., None] * 0.85 *
                       (0.45 + 0.55 * weight), 0, 1)
    else:
        e = np.clip((lum - 0.52) / 0.48, 0, 1) ** 1.6
        e = _wrap_gauss_np(e, 1.4)
        e = np.clip(e * 1.6, 0, 1)
    tint = (hex_mean(target_hex) / 255.0 / max(
        hex_mean(target_hex).mean() / 255.0, 1e-3)) * weight
    return np.clip(albedo * e[..., None] * (0.55 + 0.45 * tint[None, None, :]),
                   0, 1)


def render(ctx: PlaneContext) -> np.ndarray:
    albedo = ctx.albedo
    if ctx.mineral_mask is not None:
        albedo = wrap_shrink((albedo * 255).astype(np.uint8), ctx.size).astype(np.float32) / 255

    data = emissive_data(albedo, ctx.name, ctx.target_hex, ctx.mineral_mask)
    if data is None:
        return np.zeros((ctx.size, ctx.size, 3), dtype=np.uint8)

    rgb = (np.clip(data, 0, 1) * 255).astype(np.uint8)
    return wrap_shrink(rgb, ctx.size) if rgb.shape[:2] != (ctx.size, ctx.size) else rgb
