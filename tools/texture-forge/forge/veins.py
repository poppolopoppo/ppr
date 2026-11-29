"""Cavity-vein ore recipes and mineral identity registry."""

from __future__ import annotations

from typing import Dict, Optional

import numpy as np

from .structure import h32


# --------------------------------------------------------------------------
# cavity-vein ore model — the mineral is deposited in the host's cavities
# --------------------------------------------------------------------------
# STAIN  : the host rock tone.  The host is a STAINED rock: it carries the
#          ore's hue at low chroma, so the tile's mean reads as that ore at
#          gameplay distance (a neutral grey host collapses every ore to the
#          same grey — measured dE 5.8 between copper and uranium).
# VEIN   : the saturated mineral tone deposited in the rock's cavities, plus
#          a secondary mineral phase (oxidation / alteration product).
# gloss  : the vein's roughness target.
#
# The three colours are deliberately separated: copper is warm orange, iron
# is deep blood red, uranium is green, autunite is yellow-green. Applied
# AFTER the GPU augment (so the augment never sees the vein relief) and
# BEFORE the downscale/flatten; the vein relief therefore also drives the
# derived normal/height/AO maps, and the vein is the most chromatic region,
# so the existing `_mineral_footprint` machinery lights exactly the vein
# network. The retint target is the stain, not the game swatch, so the five
# vein materials' augment cache keys change and they legitimately re-run on
# the GPU.
ORE_VEIN: Dict[str, dict] = {
    "wolframite": dict(stain="#6E7A94",
                       vein=("#A8B4CE", "#D2DCEC", "#3E4A66"),
                       alt="#8A7050", gloss=0.24),
    "copper_ore": dict(stain="#A9713C",
                       vein=("#D98A44", "#F0B87C", "#8A4A22"),
                       alt="#3FB08E", gloss=0.30),
    "iron_ore": dict(stain="#8E3524",
                     vein=("#BC3A22", "#DC6A42", "#5E1408"),
                     alt="#7E5A44", gloss=0.24),
    "uranium_ore": dict(stain="#3E9A52",
                        vein=("#3ED268", "#7CE89C", "#0E6B2C"),
                        alt="#C8D840", gloss=0.34),
    "autunite": dict(stain="#9AAA38",
                     vein=("#D6E84E", "#F0F8A0", "#7C8818"),
                     alt="#DFFF4F", gloss=0.28),
}

# shared tuning knobs for the vein deposit (one place to re-tune the model)
VEIN_PARAMS = dict(threshold=0.45, width=2.5, cover=0.78, strength=0.92,
                   alt_fraction=0.28)


def cavity_field(alb: np.ndarray) -> np.ndarray:
    """The host rock's cavity network: the dips between chunk faces."""
    from forge.diffusion.channels import _wrap_gauss_np, height_from_albedo
    h = height_from_albedo(alb)
    h = (h - h.min()) / max(float(h.max() - h.min()), 1e-6)
    return np.clip(_wrap_gauss_np(h, 6.0) - h, 0, 1)


def ore_veins(alb: np.ndarray, name: str, spec: dict,
              params: Optional[dict] = None, return_mask: bool = False):
    """Ore mineral deposited in the host rock's cavity network.

    The vein mask is the rock's own crevice field, widened into a mineral
    body and gated to a coherent lode subset, so veins run in connected
    regions instead of a uniform mesh. Deterministic via `h32("fn"+name)`
    and wrap-safe (only rolls and wrapped blurs).
    """
    from forge.diffusion.channels import _wrap_gauss_np
    p = dict(VEIN_PARAMS)
    if params:
        p.update(params)
    S = alb.shape[0]
    rng = np.random.default_rng(h32("fn" + name))

    # the vein mask: the rock's own crevices, widened into a mineral body
    m = np.clip(cavity_field(alb) / p["threshold"], 0, 1)
    m = np.clip(_wrap_gauss_np(m, p["width"]) * 1.6, 0, 1)

    # only a coherent lode subset carries ore, so veins run in connected
    # regions instead of a uniform mesh
    zone = _wrap_gauss_np(rng.random((S, S)).astype(np.float32), S * 0.13)
    zone = (zone - zone.min()) / max(float(zone.max() - zone.min()), 1e-6)
    m = np.clip(m * np.clip((zone - (1.0 - p["cover"])) / 0.20, 0, 1), 0, 1)
    m = m * m * (3 - 2 * m)

    primary = np.array([[int(h[i:i + 2], 16) for i in (1, 3, 5)]
                        for h in spec["vein"]], np.float32) / 255.0
    alt_col = np.array([int(spec["alt"][i:i + 2], 16) for i in (1, 3, 5)],
                       np.float32) / 255.0
    which = _wrap_gauss_np(rng.random((S, S)).astype(np.float32), S * 0.09)
    which = (which - which.min()) / max(float(which.max() - which.min()), 1e-6)
    use_alt = np.clip((which - (1.0 - p["alt_fraction"])) / 0.12, 0, 1)[..., None]

    tone = _wrap_gauss_np(rng.random((S, S)).astype(np.float32), S * 0.045)
    tone = (tone - tone.min()) / max(float(tone.max() - tone.min()), 1e-6)
    idx = np.clip((tone * len(primary)).astype(int), 0, len(primary) - 1)
    col = primary[idx] * (1 - use_alt) + alt_col * use_alt

    # a thin metallic lip where the vein meets the rock face
    edge = np.clip(m - _wrap_gauss_np(m, 1.3), 0, 1)
    col = np.clip(col + edge[..., None] * 0.18, 0, 1)

    k = (m * p["strength"])[..., None]
    out = alb * (1 - k) + col * k
    # dark contact seam at the vein boundary
    seam = np.clip((np.abs(m - np.roll(m, 1, 1)) +
                    np.abs(m - np.roll(m, 1, 0))) * 1.6, 0, 1)
    out = np.clip(out * (1 - 0.26 * seam[..., None]), 0, 1)
    res = np.clip(_wrap_gauss_np(out, 0.45) * 0.3 + out * 0.7, 0, 1
                  ).astype(np.float32)
    if return_mask:
        # the vein's OWN footprint: the channel writers key on the deposit
        # that was painted, not on a saturation threshold that can pick up
        # unrelated bright rock
        return res, m.astype(np.float32)
    return res

# --------------------------------------------------------------------------
# iconic ore/crystal identities — readability beats geology
# --------------------------------------------------------------------------
# Popular culture recognition is the point here: uranium reads as vivid green
# crystal clusters, copper as verdigris + native-copper facets, iron as
# rust-orange facets, wolframite as cold steel-blue, and the crystal family
# gets larger, higher-contrast facets in its own hue.
#
# The registry is now an INDEX of the two mineral models: the five ores are
# cavity veins (their colours live in ORE_VEIN) and the eight gems are
# faceted solids (their colours live in GEM_SPEC). The mineral relief is
# applied AFTER the GPU augment (so the augment never sees it) and BEFORE
# the downscale/flatten; it therefore also drives the derived
# normal/height/AO maps.
SIGNATURE = {
    "uranium_ore": dict(mode="vein"),
    "autunite": dict(mode="vein"),
    "copper_ore": dict(mode="vein"),
    "iron_ore": dict(mode="vein"),
    "wolframite": dict(mode="vein"),
    "azurite": dict(mode="gem"),
    "fluorite": dict(mode="gem"),
    "crystal": dict(mode="gem"),
    "clear_quartz": dict(mode="gem"),
    "diamond": dict(mode="gem"),
    "emerald": dict(mode="gem"),
    "ruby": dict(mode="gem"),
    "sulfur": dict(mode="gem"),
}


GLOW_METALS = {"copper_ore", "iron_ore", "uranium_ore", "autunite", "wolframite"}
