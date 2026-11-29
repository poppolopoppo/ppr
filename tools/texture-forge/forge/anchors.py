"""Diffusion anchor recipes with explicit scratch inputs."""

from __future__ import annotations

from pathlib import Path
from typing import Dict

import numpy as np
from PIL import Image

from .structure import h32


MASTER7 = {"sediment", "clay", "dark_rock", "metal_ore", "crystal",
           "cavern", "water"}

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


def new_family_anchor(sampler, fam: str, src: np.ndarray, spec: Dict, anchor_root: Path) -> None:
    from forge.diffusion.prompting import NEGATIVE, colour_words, STYLE_SUFFIX

    info = NEW_FAMILIES[fam]
    src = match_lum(src, spec)                             # paint ramp first
    words = ", ".join(colour_words(c) for c in info["palette"])
    prompt = (f"{info['subject']}, {words} palette, "
              f"saturated stylised surface detail, {STYLE_SUFFIX}")
    seeds = [0xD1FFED + h32(fam),
             int(0xD1FFED + h32(fam) * 2654435761 % (1 << 30)),
             int(0xD1FFED + h32(fam) * 40503 % (1 << 30))]
    print(f"[anchor] {fam}: img2img 512^2 (3 single-image calls)")
    imgs = np.stack([sampler.img2img([prompt], src, 512, [s], 3, 0.7,
                                     0.55, NEGATIVE)[0] for s in seeds])
    anchor_root.mkdir(parents=True, exist_ok=True)
    for k, im in enumerate(imgs[:-1]):
        Image.fromarray((im * 255).astype(np.uint8)).save(
            anchor_root / f"{fam}_variant_{k}.png")
    Image.fromarray((imgs[-1] * 255).astype(np.uint8)).save(
        anchor_root / f"{fam}_master.png")


def _background_prompt(name: str) -> str:
    from forge.diffusion.prompting import STYLE_SUFFIX

    hue_words = ("deep violet-blue shadows, distant amber glow pockets"
                 if "frontier" in name else
                 "earthy amber shadows, warm deep browns"
                 if "hollows" in name else
                 "cool slate shadows with faint warm lamps")
    kind = ("rounded far-cavern rock silhouettes in misty depth layers"
            if "caverns" in name or "distant" in name else
            "backwall carved dark rock face with soft dents"
            if "backwall" in name else
            "half-hidden rocky formations jutting from the dark")
    return (f"dark distant cavern background fill, {kind}, {hue_words}, "
            f"stylised game background, soft depth layers, {STYLE_SUFFIX}")


def background_rgb(sampler, name: str, seed: int) -> np.ndarray:
    from forge.diffusion.prompting import NEGATIVE
    from forge.diffusion.sampler import stable_seed

    return sampler.txt2img([_background_prompt(name)], 512, [stable_seed(name, seed)], 3, 0.7, NEGATIVE)[0]


def background_anchor(sampler, name: str, init: np.ndarray, anchor_root: Path) -> None:
    from forge.diffusion.prompting import NEGATIVE

    h = h32(name)
    prompt = _background_prompt(name)
    seeds = [0x9ABC + (h & 0xFFFF), 0x9ABE + (h & 0xFFFF)]
    imgs = np.stack([sampler.img2img([prompt], init, 512, [s], 3, 0.7,
                                     0.40, NEGATIVE)[0] for s in seeds])
    anchor_root.mkdir(parents=True, exist_ok=True)
    k = h % len(imgs)
    Image.fromarray((imgs[k] * 255).astype(np.uint8)).save(
        anchor_root / f"bg__{name}.png")


def _build_legacy_anchors(*, anchor_root: Path, cache_root: Path, background_textures: Path,
                          materials: dict, sampler_factory) -> None:
    need_fams = [f for f in NEW_FAMILIES if not (anchor_root / f"{f}_master.png").exists()]
    # background names + init need no GPU until we get here
    bgs = sorted(
        path.stem for path in background_textures.glob("background*.png")
        if "_normal" not in path.stem)
    need_bgs = [b for b in bgs if not (anchor_root / f"bg__{b}.png").exists()]
    if not need_fams and not need_bgs:
        print("[anchors] cache complete")
        return
    print(f"[anchors] generating {len(need_fams)} families "
          f"+ {len(need_bgs)} backgrounds (one model load)")
    sampler = sampler_factory()
    for fam in need_fams:
        src = load_rgb(cache_root / f"{NEW_FAMILIES[fam]['src']}_master.png")
        new_family_anchor(sampler, fam, src, materials[fam], anchor_root)
    for b in need_bgs:
        init = load_rgb(background_textures / f"{b}.png")
        background_anchor(sampler, b, init, anchor_root)


def build_anchors(sampler, reference: dict, family: str, size: int, seed: int) -> np.ndarray:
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
        sampler, {family: prompt}, NEGATIVE, family, size, seed, 3, 0.7,
        0.55 if custom else 0.35, np.asarray(init, dtype=np.float32),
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
