"""pprdif.prompting
==================
Deterministic per-material prompts built from reference_spec.json.

Every prompt is a pure function of the spec entry: material label, palette
hex -> colour words, luminance/contrast descriptors. The same dict is reused
by tests and the CLI.
"""
from __future__ import annotations

from typing import Dict, List, Tuple

from pprlib.core import PALETTES

STYLE_SUFFIX = ("stylized game asset, chunky texture bombing, toplight, "
                "Ghibli-reminded dark fantasy mining biome, matte in-game "
                "tiles texture, flat shading, no seams, no streaks, "
                "no grid lines, no UI, no text, no watermark")

NEGATIVE = ("seams, tiling artifacts, visible grid, checkerboard, gradient "
            "bands, horizontal lines, text, letters, numbers, logo, "
            "watermark, signature, UI panel, icons, buttons, slider tracks, "
            "keyboard shortcuts, drop shadow, hard framed border, vignette "
            "frame, photograph, human, face, hands, blurry")

# canonical material key -> spec entry key in reference_spec.json
SPEC_KEY = {"sediment": "sediment", "clay": "clay", "dark_rock": "dark_rock",
            "metal_ore": "metal_ore", "crystal": "crystal",
            "cavern": "cavern_fill", "water": "water"}

# canonical material -> subject phrase (midground subject of the tile)
SUBJECT = {
    "sediment": "pale sand and gravel sediment bed, torn rubble piles",
    "clay": "terracotta clay earth, chunk worn soil clods",
    "dark_rock": "dense dark coal-like rock, sharp mineral facets",
    "metal_ore": "violet rock speckled with glowing metallic ore veins",
    "crystal": "dark rubble bed studded with faceted glowing purple crystal "
               "shards",
    "cavern": "distant cavern void fill, soft rounded rock silhouettes in "
              "misty depth layers",
    "water": "deep glowing blue water volume, bright foam cell network and "
             "caustic rims",
}

# named colour anchors for hex -> colour words (deterministic nearest)
_ANCHORS: List[Tuple[str, Tuple[int, int, int]]] = [
    ("black", (16, 16, 18)), ("charcoal", (40, 40, 46)),
    ("slate grey", (70, 70, 80)), ("grey", (128, 128, 132)),
    ("pale grey", (190, 190, 195)), ("white", (240, 240, 238)),
    ("brown", (104, 60, 36)), ("warm brown", (150, 90, 52)),
    ("sand", (210, 170, 110)), ("cream", (238, 214, 178)),
    ("rust orange", (168, 70, 38)), ("terracotta", (208, 108, 52)),
    ("amber", (238, 148, 60)), ("peach", (244, 170, 128)),
    ("deep purple", (40, 20, 70)), ("violet", (130, 60, 190)),
    ("lilac", (200, 150, 230)), ("magenta", (225, 60, 190)),
    ("pink", (240, 150, 180)), ("midnight blue", (8, 20, 50)),
    ("navy", (12, 52, 96)), ("azure", (30, 120, 210)),
    ("cyan", (120, 220, 250)), ("teal", (40, 128, 128)),
    ("forest green", (40, 90, 50)), ("moss", (110, 130, 80)),
    ("olive", (130, 120, 60)), ("gold", (222, 180, 60)),
    ("wine red", (110, 30, 44)), ("blood red", (170, 40, 40)),
]


def _hex_rgb(h: str) -> Tuple[int, int, int]:
    return int(h[1:3], 16), int(h[3:5], 16), int(h[5:7], 16)


def colour_words(h: str) -> str:
    """Nearest named colour for a hex swatch (plain RGB anchor distance)."""
    rgb = _hex_rgb(h)
    best, bd = "grey", 1 << 30
    for name, a in _ANCHORS:
        d = sum((rgb[i] - a[i]) ** 2 for i in range(3))
        if d < bd:
            bd, best = d, name
    return best


def luminance_descriptor(spec_entry: Dict) -> str:
    """Bright/moody descriptor from the measured luminance percentiles."""
    p = spec_entry["luminance_p"]
    mean = sum(p) / len(p)
    contrast = spec_entry.get("contrast", 100.0)
    base = ("bright" if mean > 120 else "mid-value"
            if mean > 70 else "dim low-key")
    if contrast > 150:
        return f"{base}, high contrast"
    if contrast < 90:
        return f"{base}, low soft contrast"
    return f"{base}, medium contrast"


def build_prompt(material: str, spec_entry: Dict) -> str:
    """Positive prompt for one material, deterministic from its spec entry."""
    pal = PALETTES[{"cavern": "cavern"}.get(material, SPEC_KEY[material])]
    if material == "cavern":
        pal = PALETTES["cavern"]
    words = ", ".join(dict.fromkeys(colour_words(h) for h in pal))
    lum = luminance_descriptor(spec_entry)
    return (f"{SUBJECT[material]}, {words} palette, {lum}, "
            f"saturated stylised surface detail, {STYLE_SUFFIX}")


def build_prompts(spec: Dict) -> Dict[str, str]:
    """Prompts for all 7 canonical materials, keyed by material name."""
    return {m: build_prompt(m, spec["materials"][SPEC_KEY[m]])
            for m in SPEC_KEY}
