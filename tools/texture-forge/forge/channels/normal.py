"""Linear normal planes from the shared height field."""

from __future__ import annotations

from pathlib import Path
from typing import TYPE_CHECKING

import cv2
import numpy as np
from PIL import Image

if TYPE_CHECKING:
    from . import PlaneContext


def normal_rgb(
    albedo: np.ndarray, size: int, *, height: np.ndarray | None = None,
    target_depth: float | None = None, ref_strength: float = 3.0,
) -> np.ndarray:
    """Resize height before deriving its periodic gradient, then encode XYZ."""
    from forge.diffusion.channels import height_from_albedo, normal_from_height, normal_strength, strength_for

    if height is None:
        field = height_from_albedo(albedo)
        strength = ref_strength
    else:
        field = np.asarray(height, np.float32)
        strength = normal_strength(size)

    if field.shape != (size, size):
        field = cv2.resize(field.astype(np.float32), (size, size), interpolation=cv2.INTER_AREA)
    if target_depth is not None:
        strength = strength_for(field, target_depth)

    normal = normal_from_height(field, strength)
    return np.clip((normal * 0.5 + 0.5) * 255.0, 0, 255).astype(np.uint8)


def render(ctx: PlaneContext) -> np.ndarray:
    return normal_rgb(ctx.albedo, ctx.size, height=ctx.height, target_depth=ctx.normal_depth)


def showcase_normal(path: Path) -> np.ndarray:
    with Image.open(path) as image:
        if image.mode not in ("RGB", "RGBA"):
            raise ValueError(f"{path}: expected RGB or RGBA normal pixels")
        return np.asarray(image)


def lab_flat_normal() -> np.ndarray:
    return np.broadcast_to(np.array([128, 128, 255], dtype=np.uint8), (4, 4, 3)).copy()
