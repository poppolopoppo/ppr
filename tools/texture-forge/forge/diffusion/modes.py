"""Choose an explicit provider for a material's base RGB tile."""

from collections.abc import Iterable
from dataclasses import dataclass, field
from enum import Enum

import numpy as np

from pprlib.core import MATERIAL_SPECS, render_material

from ..anchors import NEW_FAMILIES, anchor_strength, build_anchors
from ..structure import AUTHORED_SURFACES, FAMILY_OF, h32
from .models import DEFAULT_PROFILE, MODEL_PROFILES, ModelProfile
from .sampler import Sampler, stable_seed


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
    sampler: Sampler | None = None
    reference: dict | None = None
    anchors: dict[tuple, dict[int, np.ndarray]] = field(default_factory=dict)
    anchor_indices: dict[str, tuple[int, ...]] = field(default_factory=dict)
    profile: ModelProfile = field(default_factory=lambda: MODEL_PROFILES[DEFAULT_PROFILE])
    # Per-run schedule overrides (comparison variants); None keeps the profile.
    steps: int | None = None
    guidance: float | None = None
    strength: float | None = None


def _variant_transform(rgb: np.ndarray, name: str) -> np.ndarray:
    identity = h32(name)
    rgb = np.rot90(rgb, (identity >> 3) % 4)
    if (identity >> 9) & 1:
        rgb = rgb[:, ::-1]
    if (identity >> 13) & 1:
        rgb = rgb.swapaxes(0, 1)
    return np.ascontiguousarray(rgb)


def _variant_index(stem: str, family: str) -> int:
    return h32(stem) % (3 if family in NEW_FAMILIES else 4)


def anchor_plan(stems: Iterable[str]) -> dict[str, tuple[int, ...]]:
    """Select only the variant indices consumed by the requested material stems."""
    variants: dict[str, set[int]] = {}
    for stem in stems:
        if stem in AUTHORED_SURFACES or stem == "lab_white" or stem.startswith("showcase_"):
            continue
        family = FAMILY_OF.get(stem, stem)
        variants.setdefault(family, set()).add(_variant_index(stem, family))
    return {family: tuple(sorted(indices)) for family, indices in variants.items()}


def generate(ctx: GenerationContext, mode: GenerationMode) -> np.ndarray:
    """Render or load one square float RGB base tile; never change mode on a miss."""
    family = FAMILY_OF.get(ctx.name, ctx.name)
    base_family = NEW_FAMILIES.get(family, {}).get("src", family)

    if mode is GenerationMode.procedural:
        recipe = base_family if base_family in MATERIAL_SPECS else "sediment"
        seed = stable_seed(ctx.name, ctx.seed)
        return np.asarray(render_material(recipe, ctx.size, seed)["albedo"], dtype=np.float32)

    variant = _variant_index(ctx.name, family)
    if mode not in (GenerationMode.cached, GenerationMode.diffusion):
        raise ValueError(f"unknown generation mode {mode!r}")
    if mode is GenerationMode.cached and ctx.sampler is None:
        raise CacheColdError(f"{family}: missing preview sampler")
    if ctx.sampler is None or ctx.reference is None:
        raise ValueError("diffusion requires a sampler and reference spec")
    if base_family not in MATERIAL_SPECS:
        raise ValueError(f"{ctx.name}: no diffusion family recipe")

    steps = ctx.profile.steps if ctx.steps is None else ctx.steps
    guidance = ctx.profile.guidance if ctx.guidance is None else ctx.guidance
    strength = anchor_strength(ctx.profile, family) if ctx.strength is None else ctx.strength
    key = (family, ctx.seed, ctx.size, steps, guidance, strength)
    variants = ctx.anchors.setdefault(key, {})
    if variant not in variants:
        requested = dict.fromkeys((*ctx.anchor_indices.get(family, ()), variant))
        missing = tuple(index for index in requested if index not in variants)
        samples = build_anchors(ctx.sampler, ctx.reference, family, ctx.size, ctx.seed,
                                steps=steps, guidance=guidance, strength=strength, indices=missing)
        variants.update(zip(missing, samples, strict=True))

    rgb = variants[variant]

    if rgb.shape != (ctx.size, ctx.size, 3):
        raise ValueError(f"{family}: expected an RGB anchor of size {ctx.size}×{ctx.size}")
    return _variant_transform(rgb, ctx.name)
