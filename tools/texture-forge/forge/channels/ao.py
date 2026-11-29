"""Ambient occlusion from the shared height field."""

from __future__ import annotations

from typing import TYPE_CHECKING, Optional

import numpy as np

from .albedo import scalar_u8

if TYPE_CHECKING:
    from . import PlaneContext


def ao_data(albedo: np.ndarray, h: Optional[np.ndarray] = None
            ) -> np.ndarray:
    """HxW in [0,1]: white = unobstructed, dark = occluded (G6 chain)."""
    from forge.diffusion.channels import ao_from_height, height_from_albedo
    if h is None:
        h = height_from_albedo(albedo)
    return np.clip(ao_from_height(h), 0, 1)


def render(ctx: PlaneContext) -> np.ndarray:
    return scalar_u8(ao_data(ctx.albedo, ctx.height), ctx.size)
