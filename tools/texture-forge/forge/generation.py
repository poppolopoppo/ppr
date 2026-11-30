"""Compose the existing material recipes into the inputs shared by six planes."""

from pathlib import Path
from runpy import run_path
from typing import Callable

import cv2
import numpy as np
from PIL import Image

from .anchors import load_rgb
from .channels import PlaneContext
from .channels.albedo import _wrap_resize, flatten_tile
from .channels.height import ADOPTED_V10, adopt_height
from .color import _chip_scale, gray, hex_mean, retint
from .diffusion import CacheColdError, GenerationContext, GenerationMode, generate
from .diffusion.augment import _augment_post, augmentation_cache_path, diffuse_augmentation
from .diffusion.channels import height_from_albedo
from .gems import (
    GEM_CLUSTER_PER, GEM_COVERAGE_MAX, GEM_COVERAGE_TARGET, GEM_SIZE_CLASSES, GEM_SPEC,
    gem_crystals, gem_embed_apron, gem_paint, gem_relief,
)
from .structure import AUTHORED_SURFACES, GASES, h32, vary_structure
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
    if mode is GenerationMode.cached:
        if ctx.cache_root is None:
            raise CacheColdError(f"{ctx.name}: no augmentation cache root")
        path = augmentation_cache_path(ctx.cache_root, ctx.name, tint)
        try:
            raw = load_rgb(path)
        except FileNotFoundError as error:
            raise CacheColdError(f"{ctx.name}: missing augmentation {path}") from error
        if raw.shape != albedo.shape:
            raise ValueError(f"{path}: augmentation dimensions do not match its anchor")
    else:
        profile = ctx.profile
        raw = diffuse_augmentation(
            ctx.sampler, albedo, ctx.name, tint, seed=ctx.seed,
            steps=profile.steps if ctx.steps is None else ctx.steps,
            guidance=profile.guidance if ctx.guidance is None else ctx.guidance,
            strength=profile.augment_strength)

    return _augment_post(raw, albedo)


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

    if name in AUTHORED_SURFACES:
        if authored_base is None:
            raise ValueError(f"{name}: missing a fresh procedural surface base")
        value = gray(authored_base)
        albedo = np.clip(value[..., None] / max(float(value.mean()), 1e-4) * (hex_mean(tint) / 255), 0, 1)
    else:
        anchor = generate(ctx, mode)
        if raw_sink is not None:
            raw_sink(name, anchor)
        base = vary_structure(anchor, name)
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
    analytic = cv2.resize(height_from_albedo(albedo), (size, size), interpolation=cv2.INTER_AREA)
    relief, gate = adopt_height(
        name, detail, flat, analytic, normal_depth, pinned=name in ADOPTED_V10, restore_lowmid=True,
    )
    if not gate["adopted"]:
        relief = analytic
    if crystals is not None:
        relief, _ = gem_relief(crystals, relief)
    if mineral is not None:
        mineral = cv2.resize(mineral, (size, size), interpolation=cv2.INTER_AREA)

    depth = None if gate["adopted"] else normal_depth
    return PlaneContext(albedo, relief, name, tint, size, roughness, depth, mineral, flat)
