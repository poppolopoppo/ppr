"""Diffusion anchor recipes with explicit scratch inputs."""

from __future__ import annotations

from pathlib import Path
from typing import Dict

import numpy as np
from PIL import Image

# new anchor families from the sheet-3 art direction
NEW_FAMILIES = {
    "muck": {
        "src": "sediment",
        "palette": ["#2B4438", "#537354", "#79A986", "#12312B"],
        "subject": "dark sludge bed of clustered round moss-green pebbles, "
                   "wet sheen, dense small stones",
    },
    "refined_carbon": {
        "src": "dark_rock",
        "palette": ["#23252E", "#34363F", "#4A4D54", "#16181D"],
        "subject": "shattered graphite carbon bed, sharp flaky dark petals "
                   "with charcoal dust",
    },
    "rusted_ore": {
        "src": "metal_ore",
        "palette": ["#6A4A44", "#9A5C3A", "#C17F46", "#3E2B26"],
        "subject": "rusty orange iron-stained rock chunks, weathered pitted "
                   "ore with ochre crust",
    },
    "halite": {
        "src": "crystal",
        "palette": ["#9BA3B6", "#C9CDD8", "#EDF1F6", "#6C7385"],
        "subject": "pale cubic salt crystal clusters on dark bed, translucent "
                   "glowing cubes",
    },
}


def load_rgb(path: Path | str) -> np.ndarray:
    with Image.open(path) as image:
        return np.asarray(image.convert("RGB")).astype(np.float32) / 255.0


def match_lum(src: np.ndarray, ref: Dict) -> np.ndarray:
    """Local luminance mapping, robust to shorter measured percentile lists."""
    from forge.diffusion.channels import _lum
    cur = _lum(src)
    ref_p = np.array(ref["luminance_p"][:7], np.float32) / 255.0
    n = len(ref_p)
    anchors = np.array([5, 10, 25, 50, 75, 90, 95], np.float32)[:n]
    cur_p = np.percentile(cur, anchors).astype(np.float32)
    lut = np.interp(np.linspace(0, 1, 256), cur_p, ref_p).astype(np.float32)
    tgt = lut[np.clip((cur * 255).astype(np.int32), 0, 255)]
    return np.clip(src * (tgt / np.maximum(cur, 1e-3))[..., None], 0, 1
                   ).astype(np.float32)


BACKGROUND_PROMPT_PREFIX = (
    "Seamless repeating grayscale game backdrop, pale neutral values, matte "
    "diffuse tone, broad quiet space, flat even illumination, abstract shapes "
    "continuing beyond the tile.")

# Authored shape language per background layer. The backdrop is a pale, matte,
# exactly grayscale value field: distance comes from occlusion, edge softness
# and localized light, while blue, amber and violet belong to the lighting.
BACKGROUND_LAYERS = {
    "frontier_distant":
        "Open mineral haze. One broad oblique drift breaks into soft uneven "
        "patches and fades away; most of the field has no traceable outline.",
    "frontier_caverns":
        "Long quiet recesses beneath interrupted shelf shoulders. A few soft "
        "arcs enter and leave the field; the space between them reads before "
        "the shelves.",
    "frontier_formations":
        "Low broken lobes of sediment crossing in loose diagonal groups, "
        "rounded shoulders and a few blunt ends, wide empty spaces between "
        "groups.",
    "frontier_backwall":
        "Worn chalky shelf faces seen straight on, shallow broad dents and "
        "short interrupted ledges, soft edges, generous untouched stone.",
    "hollows_distant":
        "Deep open space suggested by slowly turning veils. Broad quiet "
        "intervals, soft asymmetric changes of value, no enclosed centre and "
        "no countable hollows.",
    "hollows_caverns":
        "Partial concave shoulders overlap at unequal depths, one edge legible "
        "for a short distance before dissolving. Leave wide gaps; never "
        "complete a ring or a tunnel mouth.",
    "hollows_formations":
        "Blunt inward folds around asymmetric hollows, paired curved "
        "shoulders separated by quiet gaps, soft cut-paper shapes in "
        "neighboring grays.",
    "hollows_backwall":
        "Weathered stone with broad thumbprint depressions, interrupted rims "
        "and a few flattened saddles, quiet matte interiors, no drilled "
        "holes.",
    "lighting_showcase_distant":
        "A quiet open field with a barely visible broad change of plane fading "
        "at both ends. No distinct shape for the eye to settle on.",
    "lighting_showcase_caverns":
        "Two or three scales of shallow planar overlap, long soft "
        "transitions, calm open field, understated changes in gray value.",
    "lighting_showcase_formations":
        "Sparse low wedges with rounded ends, angled in different "
        "directions, separated by generous plain gray areas, gently softened "
        "boundaries.",
    "lighting_showcase_backwall":
        "Broad satinless stone faces with sparse shallow bevel shapes, mostly "
        "flat continuous gray, subtle edges that leave room for projected "
        "light.",
}

# Checklist for the backdrop: the light owns these colours. At three steps the
# negative is weak, so the positive prompt and the finish must work without it.
BACKGROUND_NEGATIVE = (
    "colored light, magenta, violet, amber glow, neon, emissive crystals, "
    "lamps, bloom, highlights, cast shadows, black void, vignette, "
    "spotlight, horizon, landscape, tunnel entrance, stalactites, boulders, "
    "brickwork, pipes, characters, symbols, grid, stripes, checkerboard, "
    "sharp grain, frame, text, watermark")


def _background_prompt(name: str) -> str:
    key = name.removeprefix("background_")
    text = BACKGROUND_LAYERS.get(key)
    if text is None:
        raise ValueError(f"{name}: no authored background prompt")
    return f"{BACKGROUND_PROMPT_PREFIX} {text}"


def anchor_strength(profile, family: str) -> float:
    """Image-to-image strength this profile uses for one anchor family."""
    return profile.custom_strength if family in NEW_FAMILIES else profile.anchor_strength


def background_rgb(sampler, name: str, seed: int, *, steps: int,
                   guidance: float) -> np.ndarray:
    from forge.diffusion.sampler import stable_seed

    return sampler.txt2img([_background_prompt(name)], 512,
                           [stable_seed(name, seed)], steps, guidance,
                           BACKGROUND_NEGATIVE)[0]


def build_anchors(sampler, reference: dict, family: str, size: int, seed: int, *,
                  steps: int, guidance: float, strength: float) -> np.ndarray:
    """Render one family's variants and master from a fresh procedural canvas."""
    from pprlib.core import render_material
    from .diffusion.prompting import NEGATIVE, SPEC_KEY, STYLE_SUFFIX, build_prompt, colour_words
    from .diffusion.sampler import sample_variants, stable_seed

    custom = NEW_FAMILIES.get(family)
    base_family = custom["src"] if custom else family
    init = render_material(base_family, size, stable_seed(family, "base", seed))["albedo"]

    if custom:
        init = match_lum(init, reference["materials"][family])
        words = ", ".join(colour_words(chip) for chip in custom["palette"])
        prompt = f"{custom['subject']}, {words} palette, saturated stylised surface detail, {STYLE_SUFFIX}"
    else:
        prompt = build_prompt(family, reference["materials"][SPEC_KEY[family]])

    return sample_variants(
        sampler, {family: prompt}, NEGATIVE, family, size, seed, steps,
        guidance, strength, np.asarray(init, dtype=np.float32),
        n_images=3 if custom else 5,
    )


# Subjects for the per-material GPU augmentation prompt (canonical
# families; NEW_FAMILIES carry their own 'subject' entry).
SUBJECTS = {
    "sediment": "sandy desert sediment pebble bed",
    "clay": "warm clay lumps",
    "dark_rock": "dark basaltic rock bed",
    "metal_ore": "ore chunks embedded in rock",
    "crystal": "crystal shard cluster",
    "cavern": "swirling cave gas volume",
    "water": "glowing liquid volume",
}
