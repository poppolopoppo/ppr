"""Material roughness and mineral ownership."""

from __future__ import annotations

from typing import TYPE_CHECKING, Optional

import numpy as np

from ..gems import GEM_SET
from ..veins import GLOW_METALS, ORE_VEIN
from .albedo import scalar_u8, wrap_shrink
from .height import _mineral_footprint

if TYPE_CHECKING:
    from . import PlaneContext


def roughness_data(alb: np.ndarray, base: float,
                   name: Optional[str] = None,
                   h: Optional[np.ndarray] = None,
                   mineral_mask: Optional[np.ndarray] = None) -> np.ndarray:
    """Surface roughness with glossy mineral regions in a matte matrix."""
    from forge.diffusion.channels import roughness_from_albedo
    if name in GLOW_METALS:
        if mineral_mask is None:
            mineral_mask = _mineral_footprint(alb, alb)
        # the vein gloss target is per-ore (ORE_VEIN); the 0.22 fallback
        # keeps a glow metal without a registry entry describable
        gloss = ORE_VEIN.get(name, {}).get("gloss", 0.22)
        return (0.95 * (1.0 - mineral_mask)
                + gloss * mineral_mask).astype(np.float32)
    if name in GEM_SET and mineral_mask is not None:
        # the crystal facets take the game's own declared roughness for the
        # material, clamped so even the dullest gem still reads as polished
        # against the matte rock; the rock around them stays matte
        gloss = float(np.clip(base, 0.02, 0.55))
        return (0.95 * (1.0 - mineral_mask)
                + gloss * mineral_mask).astype(np.float32)
    return roughness_from_albedo(alb, float(np.clip(base, 0.02, 1.0)),
                                 name=name, h=h)


def render(ctx: PlaneContext) -> np.ndarray:
    albedo = ctx.albedo
    if ctx.mineral_mask is not None:
        albedo = wrap_shrink((albedo * 255).astype(np.uint8), ctx.size).astype(np.float32) / 255

    data = roughness_data(albedo, ctx.roughness, ctx.name, ctx.height, ctx.mineral_mask)
    return scalar_u8(data, ctx.size)
