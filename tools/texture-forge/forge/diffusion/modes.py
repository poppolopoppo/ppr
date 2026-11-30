"""Choose an explicit provider for a material's base RGB tile."""

from dataclasses import dataclass, field
from enum import Enum
from pathlib import Path

import numpy as np

from pprlib.core import MATERIAL_SPECS, render_material

from ..anchors import NEW_FAMILIES, anchor_strength, build_anchors, load_rgb
from ..structure import FAMILY_OF, h32
from .models import DEFAULT_PROFILE, MODEL_PROFILES, ModelProfile
from .revision import cache_revision
from .sampler import Sampler, stable_seed


# Bump when the anchor sampler or pipeline changes without changing its inputs.
# v2: the turbo profile moved from 3 steps / guidance 0.7 to 4 steps / 1.0.
ANCHOR_REVISION = 2


class GenerationMode(str, Enum):
    diffusion = "diffusion"
    cached = "cached"
    procedural = "procedural"


class CacheColdError(FileNotFoundError):
    """A cached preview is missing a required input."""


@dataclass(frozen=True)
class GenerationContext:
    name: str
    size: int = 512
    seed: int = 11
    cache_root: Path | None = None
    sampler: Sampler | None = None
    reference: dict | None = None
    anchors: dict[tuple[str, int, int], np.ndarray] = field(default_factory=dict)
    profile: ModelProfile = field(default_factory=lambda: MODEL_PROFILES[DEFAULT_PROFILE])
    # Per-run schedule overrides (comparison variants); None keeps the profile.
    steps: int | None = None
    guidance: float | None = None
    strength: float | None = None


def anchor_cache_paths(cache_root: Path, family: str, variant: int) -> tuple[Path, Path]:
    """Versioned master and variant paths for one cached family anchor."""
    revision = cache_revision("anchor", ANCHOR_REVISION)
    return (cache_root / f"{family}_{revision}_master.png",
            cache_root / f"{family}_{revision}_variant_{variant}.png")


def _variant_transform(rgb: np.ndarray, name: str) -> np.ndarray:
    identity = h32(name)
    rgb = np.rot90(rgb, (identity >> 3) % 4)
    if (identity >> 9) & 1:
        rgb = rgb[:, ::-1]
    if (identity >> 13) & 1:
        rgb = rgb.swapaxes(0, 1)
    return np.ascontiguousarray(rgb)


def generate(ctx: GenerationContext, mode: GenerationMode) -> np.ndarray:
    """Render or load one square float RGB base tile; never change mode on a miss."""
    family = FAMILY_OF.get(ctx.name, ctx.name)
    base_family = NEW_FAMILIES.get(family, {}).get("src", family)

    if mode is GenerationMode.procedural:
        recipe = base_family if base_family in MATERIAL_SPECS else "sediment"
        seed = stable_seed(ctx.name, ctx.seed)
        return np.asarray(render_material(recipe, ctx.size, seed)["albedo"], dtype=np.float32)

    variant = h32(ctx.name) % (3 if family in NEW_FAMILIES else 4)
    if mode is GenerationMode.cached:
        if ctx.cache_root is None:
            raise CacheColdError(f"{family}: no cache root")
        master, path = anchor_cache_paths(ctx.cache_root, family, variant)
        try:
            rgb = load_rgb(path if path.is_file() else master)
        except FileNotFoundError as error:
            raise CacheColdError(f"{family}: missing anchor {master}") from error
    elif mode is GenerationMode.diffusion:
        if ctx.sampler is None or ctx.reference is None:
            raise ValueError("diffusion requires a sampler and reference spec")
        if base_family not in MATERIAL_SPECS:
            raise ValueError(f"{ctx.name}: no diffusion family recipe")
        key = (family, ctx.seed, ctx.size)
        if key not in ctx.anchors:
            ctx.anchors[key] = build_anchors(
                ctx.sampler, ctx.reference, family, ctx.size, ctx.seed,
                steps=ctx.profile.steps if ctx.steps is None else ctx.steps,
                guidance=ctx.profile.guidance if ctx.guidance is None else ctx.guidance,
                strength=(anchor_strength(ctx.profile, family)
                          if ctx.strength is None else ctx.strength))
        rgb = ctx.anchors[key][variant]
    else:
        raise ValueError(f"unknown generation mode {mode!r}")

    if rgb.shape != (ctx.size, ctx.size, 3):
        raise ValueError(f"{family}: expected an RGB anchor of size {ctx.size}×{ctx.size}")
    return _variant_transform(rgb, ctx.name)
