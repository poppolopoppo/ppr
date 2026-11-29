"""Render one of the six terrain planes from a shared material context."""

from dataclasses import dataclass

import numpy as np

from . import albedo, ao, emissive, height, normal, roughness


@dataclass(frozen=True)
class PlaneContext:
    albedo: np.ndarray
    height: np.ndarray
    name: str
    target_hex: str
    size: int
    roughness: float = 1.0
    normal_depth: float | None = None
    mineral_mask: np.ndarray | None = None
    flat_albedo: np.ndarray | None = None


_RENDERERS = {
    "albedo": albedo.render,
    "normal": normal.render,
    "ao": ao.render,
    "roughness": roughness.render,
    "height": height.render,
    "emissive": emissive.render,
}
PLANES = tuple(_RENDERERS)


def render(name: str, ctx: PlaneContext) -> np.ndarray:
    return _RENDERERS[name](ctx)
