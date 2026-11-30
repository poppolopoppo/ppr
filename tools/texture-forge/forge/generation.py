"""Compose the existing material recipes into the inputs shared by six planes."""

from pathlib import Path
from runpy import run_path
from typing import Callable

import cv2
import numpy as np
from PIL import Image

from .channels import PlaneContext
from .channels.albedo import _wrap_resize, flatten_tile
from .channels.height import ADOPTED_V10, adopt_height
from .color import _chip_scale, gray, hex_mean, retint
from .diffusion import GenerationContext, GenerationMode, generate
from .diffusion.augment import REVIEWED_TURBO_SEED, SINGLE_TURBO_CANDIDATE, diffuse_augmentation
from .diffusion.channels import height_from_albedo
from .gems import (
    GEM_CLUSTER_PER, GEM_COVERAGE_MAX, GEM_COVERAGE_TARGET, GEM_SIZE_CLASSES, GEM_SPEC,
    gem_crystals, gem_embed_apron, gem_paint, gem_relief,
)
from .structure import AUTHORED_SURFACES, GASES, PIGMENT_VALUE_FLOORS, h32, material_pigment, vary_structure
from .veins import ORE_VEIN, ore_veins
from .wear import wear_layers

TEX_SIZE = 256


def authored_surface_base(repo_root: Path, scratch: Path, name: str, size: int) -> np.ndarray:
    """Run the existing procedural writer with a private root for its outputs.

    The writer emits a 128² tile; enlarging it here is the only resample in the
    authored path, so it must read the pixels across the wrap cut. A clamped
    bicubic leaves the edge row frozen while its neighbour blends, which turns
    the masonry drawing's correct mortar joint at the wrap into a step.
    """
    recipes = run_path(str(repo_root / "scripts/Generate-WorldgenAssets.py"))
    texture = recipes["texture"]
    dest = scratch / "textures"
    dest.mkdir(parents=True, exist_ok=True)
    texture(name, recipes["MATERIAL_FAMILIES"][name], output_dir=scratch, overwrite=True)

    with Image.open(dest / f"{name}.png") as image:
        rgb = np.asarray(image.convert("RGB"), dtype=np.uint8)
    base = _wrap_resize(rgb, size, Image.Resampling.BICUBIC)
    return base.astype(np.float32) / 255


def _augment(ctx: GenerationContext, mode: GenerationMode, albedo: np.ndarray, tint: str) -> np.ndarray:
    if mode is GenerationMode.procedural:
        return albedo

    profile = ctx.profile
    reviewed_turbo = (profile.key == "turbo" and ctx.seed == REVIEWED_TURBO_SEED
                      and ctx.steps is None and ctx.guidance is None)
    candidates = 1 if reviewed_turbo and ctx.name in SINGLE_TURBO_CANDIDATE else 2
    return diffuse_augmentation(
        ctx.sampler, albedo, ctx.name, tint, seed=ctx.seed,
        steps=profile.steps if ctx.steps is None else ctx.steps,
        guidance=profile.guidance if ctx.guidance is None else ctx.guidance,
        strength=profile.augment_strength, candidates=candidates)


def prepare_terrain(
    ctx: GenerationContext, mode: GenerationMode, *, target_hex: str, roughness: float,
    normal_depth: float, size: int = TEX_SIZE, authored_base: np.ndarray | None = None,
    raw_sink: Callable[[str, np.ndarray], None] | None = None,
) -> PlaneContext:
    """Build the detailed tile, shared relief, and painted mineral ownership once."""
    name = ctx.name
    gem = GEM_SPEC.get(name)
    vein = ORE_VEIN.get(name)
    tint = vein["stain"] if vein else gem["host"] if gem else target_hex
    crystals = None
    mineral = None
    pigment = None

    if name in AUTHORED_SURFACES:
        if authored_base is None:
            raise ValueError(f"{name}: missing a fresh procedural surface base")
        if raw_sink is not None:
            raw_sink(name, authored_base)
        value = gray(authored_base)
        albedo = np.clip(value[..., None] / max(float(value.mean()), 1e-4) * (hex_mean(tint) / 255), 0, 1)
    else:
        anchor = generate(ctx, mode)
        if raw_sink is not None:
            raw_sink(name, anchor)
        pigment = material_pigment(name, anchor.shape[0])
        base = vary_structure(anchor, name, pigment=pigment)
        chips = [tint, *(_chip_scale(tint, factor) for factor in (0.62, 1.30, 0.42))]
        albedo = wear_layers(retint(base, tint, chips, lum_abs=name in GASES, seed_key=name), name)
        if gem:
            crystals, _ = gem_crystals(
                albedo, name, gem, GEM_SIZE_CLASSES, GEM_COVERAGE_TARGET, GEM_COVERAGE_MAX,
                GEM_CLUSTER_PER, seed=h32("gem" + name),
            )
            albedo, _ = gem_paint(albedo, name, gem, crystals)

        albedo = _augment(ctx, mode, albedo, tint)
        if crystals is not None:
            albedo, mineral = gem_embed_apron(albedo, crystals, h32("apron" + name))
        if vein:
            albedo, mineral = ore_veins(albedo, name, vein, return_mask=True)

    detail, flat = flatten_tile(albedo, size)
    if pigment is not None:
        # The homomorphic flatten removes baked illumination; put back only
        # the authored body pigment, using the same field as the relief input.
        body = cv2.resize(pigment, (size, size), interpolation=cv2.INTER_AREA)
        value = max(float(np.median(gray(flat))), 1e-3)
        gain = max(1.0, PIGMENT_VALUE_FLOORS.get(name, 0.0) / value)
        flat = np.clip(flat * (body * gain)[..., None], 0, 1)
    analytic = cv2.resize(height_from_albedo(albedo), (size, size), interpolation=cv2.INTER_AREA)
    relief, depth = analytic, normal_depth
    if name in ADOPTED_V10:
        relief, _ = adopt_height(name, detail, flat, analytic, normal_depth, pinned=True, restore_lowmid=True)
        depth = None
    if crystals is not None:
        relief, _ = gem_relief(crystals, relief)
    if mineral is not None:
        mineral = cv2.resize(mineral, (size, size), interpolation=cv2.INTER_AREA)
        if gem and "habit" in gem:
            # Make the quartz/diamond footprint a compositional pigment change
            # so its habit persists after albedo flattening and mip filtering.
            flat = np.clip(flat * (1.0 + 0.65 * (mineral - mineral.mean()))[..., None], 0, 1)

    return PlaneContext(albedo, relief, name, tint, size, roughness, depth, mineral, flat)
