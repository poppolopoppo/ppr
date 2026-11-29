#!/usr/bin/env python3
"""
ppr_export_stylized.py — build the stylized worldgen pack for the ppr game
=========================================================================
Turns the diffusion tileset output (output_diff/, + a few new sheet-3 anchor
families generated on the spot) into a complete, standalone game asset pack at
/home/bek/Projects/ppr/assets/worldgen/stylized:

  * every terrain colour + normal texture is generated through the pipeline:
    diffusion family anchor -> deterministic micro-variant pick + structural
    technique -> palette / luminance / chroma retint toward the game
    material's colour -> procedural wear & tear -> GPU img2img
    augmentation (best of N seeds; luminance, chroma and detail contracts)
    -> de-light / flatten to base colour -> 256x256 (or 512 for backgrounds)
  * normal maps are derived from the detailed pre-flatten albedo (height ->
    normal, the same chain that closed G5/G6 in output_diff) so the relief
    lost by flattening stays in the realtime lighting channels
  * all TOML descriptors, elements, biomes, worlds etc. are cloned verbatim
    from the default pack (same local asset names -> all references keep
    resolving inside the new pack); pack_id becomes `ppr.stylized`
  * material [appearance].color_rgba is rewritten to the generated texture's
    mean so UI swatches match the visuals
  * backgrounds keep the default alpha stencil but get fresh diffusion RGB

Validation: `app.game --validate-worldgen --worldgen-root=<pack>` CPU-only.

Usage:
    .venv/bin/python ppr_export_stylized.py            # anchors (GPU) + export
    .venv/bin/python ppr_export_stylized.py --no-gpu   # reuse cached anchors
"""
from __future__ import annotations

import argparse
import colorsys
import hashlib
import json
import os
import re
import shutil
import time
from pathlib import Path
from typing import Dict, List, Optional, Tuple

import numpy as np
from PIL import Image

from forge.anchors import MASTER7, NEW_FAMILIES, SUBJECTS, build_anchors, load_rgb, match_lum
from forge.color import _chip_scale, chips_lab, gray, hex_mean, hsv, hsv_merge, render, retint
from forge.gems import (
    GEM_CLEARANCE, GEM_CLUSTER_PER, GEM_COVERAGE_MAX, GEM_COVERAGE_TARGET,
    GEM_SET, GEM_SIZE_CLASSES, GEM_SPEC, _gem_measure_cover, _gem_rasterise,
    gem_crystals, gem_embed_apron, gem_paint, gem_relief,
)
from forge.structure import AUTHORED_SURFACES, FAMILY_OF, GASES, h32, technique_of, vary_structure
from forge.veins import ORE_VEIN, SIGNATURE, cavity_field, ore_veins
from forge.wear import wear_layers
from forge.channels.albedo import flatten_albedo, scalar_u8, wrap_shrink
from forge.channels.ao import ao_data
from forge.channels.emissive import EMISSIVE_CLASS, emissive_data
from forge.channels.height import (
    ADOPTED_V10, PHASE1, _height_lowpass, _mineral_footprint,
    _mineral_height, _restore_lowmid, decide_adopt, height_data,
    adopt_height as _adopt_height,
)
from forge.channels.roughness import roughness_data
from forge.channels.normal import normal_rgb
from forge.veins import GLOW_METALS

HERE = os.path.dirname(os.path.abspath(__file__))
sys_path = os.environ.get("PYTHONPATH", "")
if os.path.join(HERE, "pprdif") not in sys_path:
    pass

GAME = "/home/bek/Projects/ppr/assets/worldgen"
DEFAULT = os.path.join(GAME, "default")
PACK = os.path.join(GAME, "stylized")
OUT = os.path.join(HERE, "output_stylized")
ANCHORS = os.path.join(OUT, "anchors")

# Shipped terrain/sidecar tile size.  v11 doubles the v10 128px tiles; the
# diffusion source and backgrounds stay at their native resolutions.
TEX_SIZE = 256


SHOWCASE = ["showcase_housing", "showcase_pipe_horizontal",
            "showcase_pipe_vertical", "showcase_tread"]

# pbr channel sidecars: emissive class per game material
#   0        -> black emissive map
#   >0       -> glow weight in the same units-ish as [appearance].emissive_strength






# --------------------------------------------------------------------------
# anchor stage (GPU)
# --------------------------------------------------------------------------
def load_ctx():
    from pprdif.models import load_model
    return load_model("sdxl-turbo", verbose=True)






# late binding so module stays torch-free at import
def _Sampler(*a, **kw):
    from pprdif.sampler import Sampler
    return Sampler(*a, **kw)


# --------------------------------------------------------------------------
# export stage
# --------------------------------------------------------------------------








def cavity_data(albedo: np.ndarray, h: Optional[np.ndarray] = None
                ) -> np.ndarray:
    """HxW in [0,1]: bright = crevices/holes (cavity mask for GI decals).

    Coarse-minus-fine height band, same smoothing recipe as the pipeline's
    cavity-AO leg, aligned so bright pixels sit inside concave detail.
    """
    from pprdif.channels import (
        _wrap_gauss_np, height_from_albedo,
    )
    if h is None:
        h = height_from_albedo(albedo)
    hn = (h - h.min()) / max(h.max() - h.min(), 1e-6)
    # coarse-minus-fine is positive on CREVICES (a pit is below its own
    # wide blur); the inverse difference is positive on raised features,
    # which is what this channel used to ship
    cav = _wrap_gauss_np(hn, 7.0) - _wrap_gauss_np(hn, 2.0)
    cav = _wrap_gauss_np(cav, 2.6)
    return np.clip((cav - cav.min()) / max(cav.max() - cav.min(), 1e-6),
                   0, 1) ** 1.25






SEGMENT_DESCRIPTORS = {
    "_ao": ("data", "ao: white unobstructed / dark occluded (AO support)"),
    "_cavity": ("data", "cavity: bright crevices"),
    "_emissive": ("color", "emissive glow support channel"),
}


def transmittance_data(albedo: np.ndarray, name: str,
                      mineral_mask: Optional[np.ndarray] = None
                      ) -> np.ndarray:
    """Subsurface / light-transmission mask (bright = transmits light).

    Family-targeted like the game sheet's Transmittance channel: glass- and
    crystal-class materials (gems, salts, liquids, gases) carry a real
    translucent field anchored on their luminance; opaque stones keep a
    low-level thin-edge field so authored borders can still fade later.

    The gems are the exception: their family is now `dark_rock` (their
    host is rock), so their translucency is keyed on the MATERIAL, and on
    the game's own `alpha_mode` — `azurite` and `sulfur` are declared
    opaque and must not become translucent. For a gem the transmission is
    the crystal's, not the rock's, so it follows the gem mask.
    """
    from pprdif.channels import _lum
    lum = _lum(albedo)
    l_n = (lum - lum.min()) / max(lum.max() - lum.min(), 1e-6)
    fam = FAMILY_OF[name]
    if name in GEM_SET:
        if game_alpha_mode(name) == "blend":
            # the crystal transmits, the rock does not: a 0.30 host shipped
            # a transparent rock bed (Astra 2026-11-13)
            base, k = 0.04, 0.62
        else:
            base, k = 0.045, 0.10
        if mineral_mask is not None:
            return np.clip(base + k * mineral_mask, 0, 1).astype(np.float32)
        return np.clip(base + k * l_n, 0, 1).astype(np.float32)
    if name in ("water", "brine", "polluted_water"):
        base, k = 0.52, 0.34
    elif fam in ("crystal", "halite"):
        base, k = 0.30, 0.36
    elif fam == "cavern":
        base, k = 0.18, 0.26
    elif name in ("crude_oil", "magma"):
        base, k = 0.10, 0.22
    elif name in ("slime", "algae", "snow", "ice", "polluted_ice",
                  "polluted_oxygen"):
        base, k = 0.20, 0.28
    else:
        base, k = 0.045, 0.10
    return np.clip(base + k * l_n, 0, 1).astype(np.float32)




def wetness_data(alb: np.ndarray, name: str,
                 h: Optional[np.ndarray] = None) -> np.ndarray:
    """Wet film pooled in cavities + low-frequency damp patches."""
    from pprdif.channels import (
        ao_from_height, height_from_albedo, wetness_field,
    )
    if h is None:
        h = height_from_albedo(alb)
    ao = ao_from_height(h)
    w = wetness_field(h, ao, h.shape[0], h32(name))
    # wetness is a film on rock. Ore/metal surfaces are dry, cavern volumes
    # are not a wet film, and the industrial crystal is sealed; the field
    # stays an artistic support map but its scale is per class now.
    factor = {"metal_ore": 0.15, "crystal": 0.25, "cavern": 0.0}.get(
        FAMILY_OF.get(name, ""), 1.0)
    return np.clip(w * factor, 0.0, 0.95).astype(np.float32)


def fog_data(name: str, size: int = TEX_SIZE) -> np.ndarray:
    """Volumetric fog density gate: gases/liquids hazy, rocks lean."""
    from pprdif.channels import fog_field
    f = fog_field(size, h32(name))
    fam = FAMILY_OF[name]
    if fam in ("cavern", "water"):
        return np.clip(f * 1.18 + 0.10, 0, 1).astype(np.float32)
    if name in ("magma", "crude_oil", "slime", "algae"):
        return np.clip(f * 1.02, 0, 1).astype(np.float32)
    return np.clip(f * 0.66, 0, 1).astype(np.float32)




# One deterministic identity colour per material.  Sorted order makes the
# assignment stable across runs/exports; every one of the 63 materials gets a
# distinct hue, unlike the old globally-seeded watershed palette that reused
# colours between tiles. NOTE: adding or renaming a material shifts the hue
# assigned to later entries; the ids are stable for a FIXED registry.
_MATERIAL_ORDER = sorted(FAMILY_OF)
_MATERIAL_ID_RGB: Dict[str, Tuple[int, int, int]] = {}
for _i, _n in enumerate(_MATERIAL_ORDER):
    _r, _g, _b = colorsys.hsv_to_rgb(
        _i / max(len(_MATERIAL_ORDER), 1), 232 / 255.0, 238 / 255.0)
    _MATERIAL_ID_RGB[_n] = (int(round(_r * 255)),
                            int(round(_g * 255)),
                            int(round(_b * 255)))


def material_id_data(alb: np.ndarray, h: Optional[np.ndarray] = None,
                     name: Optional[str] = None) -> np.ndarray:
    """Per-material identity colour.

    Each material gets one unique, stable RGB label over the whole tile so a
    consumer can identify the material by colour.  The label is independent
    of the watershed/topology noise the old channel encoded (which reused
    hues and made different materials indistinguishable).
    """
    rgb = _MATERIAL_ID_RGB.get(name or "", (128, 128, 128))
    out = np.empty((alb.shape[0], alb.shape[1], 3), np.float32)
    out[...] = np.array(rgb, np.float32) / 255.0
    return out


def opacity_data(alb_small: np.ndarray) -> np.ndarray:
    """Authored tile border in the marching-squares top-edge language.

    The border is the iso-line of a smoothed pebble-cluster field: clusters
    push the cut outward to the tile edge, inter-cluster gaps recede up to
    ~`band` pixels, and the transition is a ~1 px anti-aliased contour.
    Interior is fully opaque. The previous 14%-of-tile smoothstep read as a
    soft gradient (the whole fade band was semi-transparent); this is a hard
    chunky cut like ref_crops/s{1,3}_ms_top_edge.png. Returns HxW alpha.
    """
    from pprdif.channels import _lum, _wrap_gauss_np
    s = alb_small.shape[0]
    l = _lum(alb_small)
    peb = _wrap_gauss_np(np.clip(l, 0, 1), 2.2)
    p_n = (peb - peb.min()) / max(peb.max() - peb.min(), 1e-6)
    # smoothed cluster field -> chunky contour (not a per-pixel threshold).
    # Lower threshold + wider band than the first hard-cut pass so isolated
    # clusters scallop the silhouette ~9% into the tile, as in the refs.
    c = np.clip((_wrap_gauss_np(p_n, 2.5) - 0.38) / 0.34, 0, 1)
    c = c * c * (3 - 2 * c)
    yy, xx = np.mgrid[0:s, 0:s].astype(np.float32)
    d = np.minimum(np.minimum(yy, xx), np.minimum(s - 1 - yy, s - 1 - xx))
    band = max(4.0, s * 0.09)
    feather = 1.1
    offset = band * (1.0 - c) - feather * c
    t = np.clip((d - offset) / feather, 0, 1)
    a = t * t * (3 - 2 * t)
    return np.clip(_wrap_gauss_np(a, 0.4), 0, 1).astype(np.float32)




AUG_VERSION = 3

# Bumped whenever ANY material's pre-augment tile changes. The augment
# cache stores an img2img result OF the tile, so a stale key would
# silently reuse diffusion detail generated over the previous bed.
# v14: the chip-snap fix changed the pre-augment tile of 50 of 58
# retint-path materials, and the ore rework changed the retint target
# (hence the key) of the five vein materials.
# v15: the gem rework moved the eight gems to the dark_rock family, the
# shatter technique and a gem-tinted host, so their pre-augment tiles
# changed too.
# v15b: the crystals are now painted BEFORE the augment, so the gems'
# pre-augment tile changed again.
# v15c: the contact shadow, the rim blend and the per-crystal coverage
# measurement changed it once more.
# v15d: the boundary apron moved POST-augment (gem_embed_apron), on the
# augmented tile's own pixels. Every pre-augment merge feature tested —
# feathered alpha, tint halo, rim splinters, rock chips biting the rim —
# was blended away by the model as a colour stain; the pre-augment tile
# is back to the clean crystals that the model renders legibly.
HOST_REVISION = 12

# Per-family detail language for the augmentation prompt. Gases/liquids and
# crystals must not be told to grow rock cracks — that was bleeding stone
# damage into every family. Stones keep the worn/weathered vocabulary.
AUG_DETAIL = {
    "sediment": "grainy sand detail, chipped pebble edges, settled dust",
    "clay": "crazed mud cracks, soft clod relief, powdery dust",
    "dark_rock": "angular fracture facets, mineral speckle, dusty crevices",
    "metal_ore": "ore vein glints, oxidized crust, mineral speckle",
    "rusted_ore": "flaking oxide crust, pitted corrosion, powdery rust",
    "crystal": "faceted glints, internal fracture lines, frosty micro-detail",
    "halite": "translucent cube facets, bright edge glints, frosty micro-detail",
    "cavern": "wispy volumetric billows, fine mist striations, soft turbulence",
    "water": "caustic filaments, foam cell detail, fine ripples",
    "muck": "soft clustered moss beads, wet organic sheen, fine fuzzy "
            "detail",
    "refined_carbon": "fine carbon grain, sharp facet highlights, dusty edges",
}

# compact style tail: subject + palette + detail must all survive CLIP's
# 77-token window, so the long generic suffix is not used here
AUG_STYLE = "chunky stylized game texture, toplight, matte, no grid, no seams"
_NOGPU_WARNED = False


def _augment_score(post: np.ndarray, alb: np.ndarray) -> float:
    """Candidate quality: detail gain MINUS grain and hue-drift penalties.

    A pure high-pass ratio rewards more texture of any kind: grain, damaged
    silhouettes and family cross-talk all score as "detail". The penalties
    are deliberately gentle — they only break ties between candidates, they
    do not reject a material's whole augment.
    """
    from pprdif.channels import _lum, _wrap_gauss_np

    def detail(x: np.ndarray) -> float:
        l = _lum(x)
        return float(np.abs(l - _wrap_gauss_np(l, 0.8)).mean())

    gain = detail(post) / max(detail(alb), 1e-6)
    ah, _, _ = hsv(np.clip(alb, 0, 1))
    oh, _, _ = hsv(np.clip(post, 0, 1))
    drift = float(np.abs(((oh - ah + np.pi) % (2 * np.pi)) - np.pi).mean())
    # >2.2x the authored high-pass energy is grain, not structure: past the
    # knee the penalty is steeper than the gain, so a pathological candidate
    # loses to a clean one (real candidates sit at 1.1-1.6x)
    penalty = 1.6 * max(0.0, gain - 2.2) + 1.5 * max(0.0, drift - 0.12)
    return gain - penalty


def _augment_post(out: np.ndarray, alb: np.ndarray) -> np.ndarray:
    """Deterministic contract for every GPU augment — applied identically on
    cache miss and cache hit (the old hit path skipped the luminance restore,
    so --no-gpu output differed from the GPU run).

    1. luminance percentile restore onto the pre-aug tile (structure stays
       augmented, brightness/contrast stay authored);
    2. hue/saturation restore toward the authored tile, allowing only a
       small amount of diffusion colour drift — this is what stops the
       purple/green cross-talk between neighbouring material families;
    3. detail preservation (half the authored mid/high-frequency band) so
       the diffusion pass naturalizes the grain without flattening it;
    4. seam blend.
    """
    from pprdif.channels import _lum, _seam_blend
    out = np.clip(out, 0, 1).astype(np.float32)
    pcta = np.array([5, 10, 25, 50, 75, 90, 95], np.float32)
    cur, ref = _lum(out), _lum(alb)
    lut = np.interp(np.linspace(0, 1, 256),
                    np.percentile(cur, pcta), np.percentile(ref, pcta))
    g = lut[np.clip((cur * 255).astype(np.int32), 0, 255)]
    out = np.clip(out * (g / np.maximum(cur, 1e-3))[..., None], 0, 1)
    ah, asat, _ = hsv(alb)
    oh, osat, ov = hsv(out)
    dh = ((oh - ah + np.pi) % (2 * np.pi)) - np.pi
    h_new = (ah + np.clip(dh * 0.18, -0.18, 0.18)) % (2 * np.pi)
    s_new = np.clip(asat * 0.86 + osat * 0.14, 0, 1)
    s_new = np.where(asat < 0.05, np.minimum(s_new, 0.05), s_new)
    out = hsv_merge(h_new, s_new, ov)
    # 3. detail preservation: keep half of the authored mid/high-frequency
    # relief (sigma 4 at source scale survives the 512 -> 256 downscale).
    # Low-strength img2img tends to flatten this grain; without the restore
    # the "augmented" tile measures less detailed than the procedural one.
    from pprdif.channels import _wrap_gauss_np
    l_out = _lum(out)
    fine = _lum(alb) - _wrap_gauss_np(_lum(alb), 4.0)
    l_new = np.clip(l_out + 0.5 * fine, 1e-3, 1.0)
    out = np.clip(out * (l_new / np.maximum(l_out, 1e-3))[..., None], 0, 1)
    return _seam_blend(out, band=10).astype(np.float32)


def gpu_augment(sampler, alb: np.ndarray, name: str, rgbhex: str,
                candidates: int = 2) -> Tuple[np.ndarray, str]:
    """GPU stylization stage.

    Runs after the host shaping/wear and — deliberately — after the gem
    crystals are painted, so the model adds its detail over them; the ore
    veins and the gem boundary apron are applied after this stage because
    the model destroys them. The authored luminance/chroma contract is
    restored by `_augment_post`. `candidates` seeds are tried and scored by
    `_augment_score` (micro-detail gain with grain and hue-drift penalties).

    The cache key is an IDENTITY key (name + authored colour + augment
    version + HOST_REVISION), not a content hash: it is stable across
    cv2 float/SIMD differences, but a changed anchor, prompt or model does
    NOT invalidate it automatically. One single-image call at a time (VRAM
    discipline)."""
    import hashlib
    from pprdif.prompting import NEGATIVE, colour_words
    tag = f"v{AUG_VERSION}c{int(candidates)}"
    # stable identity key (name + authored colour + pipeline version + host
    # revision) rather than raw pixel bytes: tiny cv2 float/SIMD differences
    # between processes were flipping 1-2 materials into a cache miss on
    # every --no-gpu rerun.
    key = hashlib.md5(
        f"{name}|{rgbhex}|{tag}|{HOST_REVISION}".encode()).hexdigest()[:16]
    path = os.path.join(ANCHORS, f"aug__{name}__{key}.png")
    if os.path.exists(path):
        return _augment_post(load_rgb(path), alb), "cache-hit"
    if sampler is None:
        global _NOGPU_WARNED
        if not _NOGPU_WARNED:
            print("[augment] --no-gpu with a cold cache: shipping "
                  "procedural-only tiles, not the GPU pack")
            _NOGPU_WARNED = True
        return alb.astype(np.float32), "procedural-only"
    fam = FAMILY_OF[name]
    subject = NEW_FAMILIES[fam]["subject"] if fam in NEW_FAMILIES else \
        SUBJECTS[fam]
    detail = AUG_DETAIL.get(fam, AUG_DETAIL["sediment"])
    if name in GEM_SET:
        # the diffusion must see the CRYSTALS it is adding detail to: the
        # prompt names the gem's own saturated colour, not the dark host
        # tint, or the model pulls the crystals toward the rock
        subject = ("dark rock bed with bright faceted crystal clusters "
                   "embedded in it")
        detail = ("angular fracture facets, mineral speckle, dusty crevices, "
                  "crystal cleavage planes")
        words = ", ".join(colour_words(GEM_SPEC[name]["palette"][1]))
    else:
        words = ", ".join(colour_words(rgbhex))
    prompt = (f"{subject}, {words} palette, {detail}, {AUG_STYLE}")
    src = (np.clip(alb, 0, 1) * 255).astype(np.uint8)
    best, best_score = None, -np.inf
    for k in range(max(1, int(candidates))):
        seed = 0xADEC0DE + h32(name) + k * 0x9E37
        raw = sampler.img2img([prompt], src.astype(np.float32) / 255.0, 512,
                              [seed], 3, 0.7, 0.38, NEGATIVE)[0]
        score = _augment_score(_augment_post(raw, alb), alb)
        if best is None or score > best_score:
            best, best_score = raw, score
    os.makedirs(ANCHORS, exist_ok=True)
    Image.fromarray((np.clip(best, 0, 1) * 255).astype(np.uint8)).save(path)
    return _augment_post(best, alb), "diffusion-aug"










# --------------------------------------------------------------------------
# shading inversion: adopt a height whose relighting reproduces the source
# --------------------------------------------------------------------------
# Materials whose lit render must reveal the structure the albedo depicts.
# SIGNATURE is the crystal/ore shard set; salt is the other visible offender.

# v10's shipped 22/63 adoption set, pinned so the 256px re-solve keeps the
# already-reviewed decision instead of re-gating on resolution-dependent
# correlation noise.  (13 SIGNATURE + salt + 8 rock/metal winners.)

# Split between the albedo-derived low/mid bands and the solver's high band
# when restoring structure into an adopted height (pixels at TEX_SIZE).

# Flat-shaded fluids/gases have no authored relief to reveal; a correlation
# win there is the solver fitting colour gradients, not surface structure.
# The plan's review focus requires them to keep v6.

_SHADING_ROWS: List[Dict] = []


def adopt_height(*args, **kwargs):
    height, row = _adopt_height(*args, **kwargs)
    _SHADING_ROWS.append(row)
    return height, row


def normal_rgba(albedo, size, default_textures="", name="", ref_strength=3.0, h=None, calibrate=True):
    from pprdif.channels import normal_depth_target

    target = None
    if (h is None or calibrate) and name and default_textures and os.path.isdir(default_textures):
        target = normal_depth_target(default_textures, name)
    rgb = normal_rgb(albedo, size, height=h, target_depth=target, ref_strength=ref_strength)
    return np.dstack((rgb, np.full((size, size), 255, dtype=np.uint8)))


def gray_rgba(g, size):
    scalar = scalar_u8(g, size)
    return np.dstack((scalar, scalar, scalar, np.full_like(scalar, 255)))













def write_shading_report() -> None:
    """Persist the per-material gate decision next to the pack manifest."""
    if not _SHADING_ROWS:
        return
    os.makedirs(OUT, exist_ok=True)
    rows = sorted(_SHADING_ROWS, key=lambda r: r["material"])
    json.dump({"materials": rows,
               "adopted": sum(1 for r in rows if r["adopted"]),
               "evaluated": len(rows)},
              open(os.path.join(OUT, "shading_inversion_report.json"), "w"),
              indent=2)


def write_extras(name: str, alb: np.ndarray, target_hex: str,
                 rough_base: float = 0.8,
                 opacity_src: Optional[np.ndarray] = None,
                 h: Optional[np.ndarray] = None,
                 mineral_mask: Optional[np.ndarray] = None) -> int:
    """Emit the 10 sidecar PBR channels + descriptor TOMLs per material.

    ao / cavity / fog / height / opacity / roughness / transmittance /
    wetness as `data` (linear gray), material_id as `color` labels,
    emissive as `color` glow. Engine side these are NOT registered in
    pack.toml (the manifest is near the 64 KiB cap); one descriptor file
    sits beside each PNG so a later consumer registers it with a
    two-line manifest entry. Returns the number of channels written.
    """
    size = TEX_SIZE
    count = 0
    for suffix, data in [
        ("_ao", gray_rgba(ao_data(alb, h), size)),
        ("_cavity", gray_rgba(cavity_data(alb, h), size)),
        ("_fog", gray_rgba(fog_data(name, size), size)),
        ("_height", gray_rgba(height_data(alb, h), size)),
        ("_roughness", gray_rgba(
            roughness_data(
                wrap_shrink((alb * 255).astype(np.uint8), size).astype(np.float32) / 255
                if mineral_mask is not None else alb,
                rough_base, name=name, h=h, mineral_mask=mineral_mask), size)),
        ("_transmittance", gray_rgba(
            transmittance_data(alb, name, mineral_mask=mineral_mask), size)),
        ("_wetness", gray_rgba(wetness_data(alb, name, h), size)),
    ]:
        save_extra(name, suffix, data, "data")
        count += 1

    def color_rgba(rgb: np.ndarray) -> np.ndarray:
        rgb = (np.clip(rgb, 0, 1) * 255).astype(np.uint8)
        if rgb.shape[:2] != (size, size):
            rgb = wrap_shrink(rgb, size)
        a = np.full((size, size, 1), 255, np.uint8)
        return np.concatenate([rgb, a], -1)

    em_albedo = (wrap_shrink((alb * 255).astype(np.uint8), size).astype(np.float32) / 255
                  if mineral_mask is not None else alb)
    em = emissive_data(em_albedo, name, target_hex, mineral_mask=mineral_mask)
    if em is None:
        em = np.zeros((size, size, 3), np.float32)
    save_extra(name, "_emissive", color_rgba(em), "color")
    count += 1

    save_extra(name, "_material_id",
               color_rgba(material_id_data(alb, h, name)), "color")
    count += 1

    op = opacity_data(wrap_shrink(
        (np.clip(opacity_src if opacity_src is not None else alb,
                 0, 1) * 255).astype(np.uint8), size
    ).astype(np.float32) / 255)
    op_u8 = (op * 255).astype(np.uint8)
    op_rgba = np.concatenate([
        np.stack([op_u8] * 3, -1), op_u8[..., None]], -1)
    save_extra(name, "_opacity", op_rgba, "data")
    count += 1
    return count


def save_extra(name: str, suffix: str, u8rgba: np.ndarray,
               interpretation: str) -> None:
    out_b = os.path.join(PACK, "textures")
    Image.fromarray(u8rgba).save(
        os.path.join(out_b, f"{name}{suffix}.png"))
    desc = os.path.join(
        out_b,
        f"asset-texture_{interpretation}_textures_{name}{suffix}_png.toml")
    if not os.path.exists(desc):
        open(desc, "w").write(
            "schema_version = 1\n"
            f'source = "textures/{name}{suffix}.png"\n'
            f'interpretation = "{interpretation}"\n'
            'mip_policy = "mitchell"\n'
            "full_chain = true\n"
            "high_quality = false\n"
            "preserve_coverage = false\n"
            "alpha_cutoff = 0.5\n")


def parse_color(path: str) -> Optional[str]:
    m = re.search(r'color_rgba = "([0-9A-F]{8})"', open(path).read())
    return m.group(1) if m else None


def parse_es(path: str) -> float:
    m = re.search(r'emissive_strength = ([0-9.]+)', open(path).read())
    return float(m.group(1)) if m else 0.0


def parse_rough(path: str) -> float:
    m = re.search(r'roughness = ([0-9.]+)', open(path).read())
    return float(m.group(1)) if m else 0.8


def game_swatch(name: str) -> str:
    """The game's own material colour, from the default pack's TOML.

    The shipped swatch is 45% of this plus 55% of the texture mean, so
    this is the half that stays anchored to the game's declared colour.
    """
    path = os.path.join(DEFAULT, "materials", f"asset-material_{name}.toml")
    return "#" + (parse_color(path) or "ABABABFF")[:6]


def game_alpha_mode(name: str) -> str:
    """The game's declared alpha mode: "blend" (translucent) or "opaque".

    The gems' translucency follows this rather than their family: the
    gems' family is now `dark_rock` (their host is rock), but `azurite`
    and `sulfur` are declared opaque by the game and must not become
    translucent.
    """
    path = os.path.join(DEFAULT, "materials", f"asset-material_{name}.toml")
    m = re.search(r'alpha_mode = "(\w+)"', open(path).read())
    return m.group(1) if m else "opaque"




def family_albedo(fam: str, orig: str) -> np.ndarray:
    if orig in AUTHORED_SURFACES:
        source = Image.open(os.path.join(DEFAULT, "textures", orig + ".png")).convert("RGB")
        return (np.asarray(source.resize((512, 512), Image.Resampling.BICUBIC),
                           np.float32) / 255, "authored-default")
    if fam in NEW_FAMILIES:
        cand = [os.path.join(ANCHORS, f"{fam}_variant_{i}.png") for i in
                range(2)] + [os.path.join(ANCHORS, f"{fam}_master.png")]
        i = min(h32(orig) % 3, 2)
        p = cand[i]
        mode = "diffusion-variant" if i < 2 else "diffusion-master"
        if not os.path.exists(p):
            p = os.path.join(ANCHORS, f"{fam}_master.png")
            mode = "diffusion-master"
        if os.path.exists(p):
            a = load_rgb(p)
        else:
            # no GPU anchor yet (e.g. --no-gpu plumbing): luminance source
            from pprlib.quality import load_spec
            sp = os.path.join(HERE, "output_diff", "cache",
                              f"{NEW_FAMILIES[fam]['src']}_master.png")
            a = match_lum(load_rgb(sp), load_spec()["materials"][fam])
            a = np.rot90(a, (h32(orig) >> 3) % 4)
            return np.clip(a, 0, 1).astype(np.float32), "fallback-tint"
    else:
        # canonical families: 4 diffused micro-variants + diffused master
        v = os.path.join(HERE, "output_diff", "variants", fam,
                         f"variant_{h32(orig) % 4}.png")
        a = load_rgb(v if os.path.exists(v) else os.path.join(
            HERE, "output_diff", "cache", f"{fam}_master.png"))
        mode = "diffusion-variant"
    # deterministic geometric variation per material: rot/flip/transpose
    # are tiling-safe and widen the per-material state space
    k = (h32(orig) >> 3) % 4
    if k:
        a = np.rot90(a, k)
    if (h32(orig) >> 9) & 1:
        a = a[:, ::-1]
    if (h32(orig) >> 13) & 1:
        a = a.swapaxes(0, 1)
    return np.ascontiguousarray(a), mode


def export_material(name: str, toml_path: str, sampler=None,
                    aug_candidates: int = 2) -> Dict:
    from pprdif.channels import _seam_blend
    fam = FAMILY_OF[name]
    target = parse_color(toml_path) or "ABABABFF"
    game_hex = "#" + target[:6]
    spec = SIGNATURE.get(name, {})
    if spec.get("mode") == "vein":
        # the host is a STAINED rock: it carries the ore's hue at low
        # chroma so the tile reads as that ore at gameplay distance.
        rgbhex = ORE_VEIN[name]["stain"]
    elif name in GEM_SET:
        # the host is a dark rock carrying a FAINT tint of the gem's own
        # hue, so the tile reads as rock with that mineral in it
        rgbhex = GEM_SPEC[name]["host"]
    else:
        rgbhex = game_hex
    chips = [rgbhex,
             _chip_scale(rgbhex, 0.62),
             _chip_scale(rgbhex, 1.30),
             _chip_scale(rgbhex, 0.42)]
    src, mode = family_albedo(fam, name)
    if name not in AUTHORED_SURFACES:
        src = vary_structure(src, name)
    if name in AUTHORED_SURFACES:
        # Neutral authored plates/blocks need pigment tinting, not the
        # natural-family hue/saturation and palette remapping path.
        value = gray(src)
        tint = hex_mean(rgbhex) / 255.0
        alb = np.clip(value[..., None] / max(float(value.mean()), 1e-4) * tint, 0, 1)
    else:
        alb = retint(src, rgbhex, chips, lum_abs=name in GASES, seed_key=name)

    crystals = None
    gem_own = None
    if name in AUTHORED_SURFACES:
        aug_mode = "authored-preserved"
    else:
        alb = wear_layers(alb, name)
        # The crystals are painted BEFORE the GPU augment, so the diffusion
        # model adds its detail over them too: the crystals then carry the
        # same micro-detail as the rock they sit in, instead of reading as
        # clean procedural polygons pasted onto an authored surface.
        if name in GEM_SET:
            crystals, _cover = gem_crystals(
                alb, name, GEM_SPEC[name], GEM_SIZE_CLASSES,
                GEM_COVERAGE_TARGET, GEM_COVERAGE_MAX, GEM_CLUSTER_PER,
                seed=h32("gem" + name))
            alb, _fields = gem_paint(alb, name, GEM_SPEC[name], crystals)
        alb, aug_mode = gpu_augment(sampler, alb, name, rgbhex,
                                    candidates=aug_candidates)
        if name in GEM_SET and crystals is not None:
            # AFTER the augment, on the augmented tile's own pixels: a
            # procedural merge painted before the model reads as a colour
            # stain and is blended away (measured), so the embedding
            # features are painted on top of what the model produced.
            alb, gem_own = gem_embed_apron(
                alb, crystals, h32("apron" + name))
    opacity_src = alb
    vein_mask = None
    if spec.get("mode") == "vein":
        # the vein relief is applied AFTER the augment, so the augment never
        # sees it; the painted footprint is kept for the channel writers
        alb, vein_mask = ore_veins(alb, name, ORE_VEIN[name],
                                   return_mask=True)
    alb_small_src = np.asarray(Image.fromarray(
        (alb * 255).astype(np.uint8)).resize(
            (TEX_SIZE, TEX_SIZE), Image.LANCZOS)
    ).astype(np.float32) / 255
    # (I, rho) pair the shading inversion sees: the detailed source after the
    # tiling seam blend, and the flat albedo it is flattened into.
    I_src = _seam_blend(alb_small_src, band=3)
    alb_small = flatten_albedo(I_src)
    import cv2
    from pprdif.channels import height_from_albedo, normal_depth_target
    h_v6 = cv2.resize(height_from_albedo(alb), (TEX_SIZE, TEX_SIZE),
                      interpolation=cv2.INTER_AREA)
    anchor = normal_depth_target(os.path.join(DEFAULT, "textures"), name)
    h_gate, gate = adopt_height(name, I_src, alb_small, h_v6, anchor,
                                pinned=name in ADOPTED_V10,
                                restore_lowmid=True)
    # One height for every height-derived channel: the normal, AO, cavity,
    # wetness and the shipped _height all read this exact field, so AO cannot
    # drift away from the height.
    h_out = h_gate if gate["adopted"] else h_v6
    gem_mask = None
    if crystals is not None:
        # the crystal solids are modelled geometry, not a colour region:
        # their relief is added to the height field after the solve, which
        # cannot represent a faceted solid
        h_out, gem_mask = gem_relief(crystals, h_out)
    out_b = os.path.join(PACK, "textures")
    rgba = np.concatenate([
        (alb_small * 255).astype(np.uint8),
        np.full((TEX_SIZE, TEX_SIZE, 1), 255, np.uint8)], -1)
    Image.fromarray(rgba).save(os.path.join(out_b, f"{name}.png"))
    npath = os.path.join(out_b, f"{name}_normal.png")
    Image.fromarray(normal_rgba(
        alb, TEX_SIZE, os.path.join(DEFAULT, "textures"), name,
        h=h_out, calibrate=not gate["adopted"])).save(npath)
    # Report what SHIPS, not what the solve produced: the encoded normal is
    # measured after the gem relief composition, in the same convention as
    # the anchor. Adopted materials now land inside the clamp band instead
    # of shipping ~2.6x the reference relief.
    _enc = np.asarray(Image.open(npath).convert("RGB"), np.float32) / 255.0
    _enc = _enc * 2.0 - 1.0
    gate["normal_mean"] = round(
        float(np.hypot(_enc[..., 0], _enc[..., 1]).mean()), 4)
    gate["normal_anchor"] = round(float(anchor), 4)
    gate["gate"] = "pinned-override" if gate.get("pinned") else "objective"
    # Channels follow the material that actually OWNS each pixel after
    # composition: the vein's painted footprint, the apron-adjusted crystal
    # ownership, or (fallback) the luminance footprint.
    mineral_mask = None
    if name in GLOW_METALS and vein_mask is not None:
        mineral_mask = cv2.resize(vein_mask.astype(np.float32),
                                  (TEX_SIZE, TEX_SIZE),
                                  interpolation=cv2.INTER_AREA)
    elif gem_own is not None:
        mineral_mask = cv2.resize(gem_own.astype(np.float32),
                                  (TEX_SIZE, TEX_SIZE),
                                  interpolation=cv2.INTER_AREA)
    channels = write_extras(name, alb, rgbhex, parse_rough(toml_path),
                            opacity_src=opacity_src, h=h_out,
                            mineral_mask=mineral_mask)
    # the shipped swatch keeps the GAME swatch as its 45% term even for the
    # vein ores (whose retint target is the stain) and for the gems (whose
    # retint target is the gem-tinted host): the render-time tint must stay
    # anchored to the game's declared colour
    mean = hex_mean(game_hex) * 0.45 + alb_small.reshape(-1, 3).mean(0) * 255 * 0.55
    roughness_mean = float(np.asarray(Image.open(os.path.join(
        out_b, f"{name}_roughness.png")).convert("L"), np.float32).mean() / 255.0)
    return {"material": name, "family": fam, "anchor": mode,
            "surface_roughness": roughness_mean,
            "technique": technique_of(name), "augment": aug_mode,
            "pbr_channels": channels, "shading": gate,
            "gem_coverage": (float(gem_mask.mean()) if gem_mask is not None
                             else None),
            "mean_rgb": [int(x) for x in mean]}


def export_background(name: str) -> Dict:
    from pprdif.channels import _seam_blend, _wrap_gauss_np
    srcp = os.path.join(DEFAULT, "textures", f"{name}.png")
    d = np.asarray(Image.open(srcp).convert("RGBA")).astype(np.float32)
    alpha = d[..., 3]
    lum_ref = gray(d[..., :3])                                  # float gray
    ap = os.path.join(ANCHORS, f"bg__{name}.png")
    if os.path.exists(ap):
        src = load_rgb(ap)
        mode = "diffusion"
    else:
        src = d[..., :3] / 255.0                                # plumbing only
        mode = "fallback-default-rgb"
    # luminance mapping onto the original background distribution
    cur = gray((src * 255)) / 255.0
    tgt = lum_ref / 255.0
    a = np.array([5, 10, 25, 50, 75, 90, 95], np.float32)
    lut = np.interp(np.linspace(0, 1, 256),
                    np.percentile(cur, a), np.percentile(tgt, a))
    g = lut[np.clip((cur * 255).astype(np.int32), 0, 255)]
    out = np.clip(src * (g / np.maximum(cur, 1e-3))[..., None], 0, 1)
    out = _seam_blend(out, band=24)
    out = _wrap_gauss_np(out, 1.0) * 0.25 + out * 0.75          # soften Grain
    m = Image.fromarray((out * 255).astype(np.uint8)).resize(
        (512, 512), Image.LANCZOS)
    rgba = np.concatenate([np.asarray(m),
                           alpha[..., None].astype(np.uint8)], -1)
    Image.fromarray(rgba).save(os.path.join(PACK, "textures", f"{name}.png"))
    return {"background": name, "anchor": mode}




def export_showcase(name: str) -> Dict:
    """Presentation props: relight the default pixels (structure-critical)."""
    from pprdif.channels import _seam_blend
    d = np.asarray(Image.open(os.path.join(
        DEFAULT, "textures", f"{name}.png")).convert("RGBA")).astype(np.float32)
    rgb = d[..., :3] / 255.0
    mean = rgb.reshape(-1, 3).mean(0)
    rgb = np.clip(rgb * (0.92 / max(mean.mean(), .05)), 0, 1)
    out = np.concatenate([(_seam_blend(rgb, band=0) * 255).astype(np.uint8),
                          d[..., 3:].astype(np.uint8)], -1)
    Image.fromarray(out).save(os.path.join(PACK, "textures", f"{name}.png"))
    n = Image.open(os.path.join(
        DEFAULT, "textures", f"{name}_normal.png")).convert("RGBA")
    n.save(os.path.join(PACK, "textures", f"{name}_normal.png"))
    return {"showcase": name, "policy": "relit-default"}


# --------------------------------------------------------------------------
def drop_lab_assets(pack: str = None) -> None:
    """Remove the lighting-lab test assets from a cloned pack.

    The lighting lab is a set of TEST-ONLY assets the game session added
    to the default pack (11 materials, 2 textures and a world file). The
    exporter does not synthesise them, so they carry no terrain identity,
    no gem identity and no vein model.

    They must not be REGISTERED either: the engine admits a pack's
    content sources under an aggregate byte limit (102400), and the lab's
    world file plus its descriptors push the cloned manifest over it, so
    the pack stops loading at all. Measured: with the lab entries present
    the stylized pack fails to load with "Content source text exceeds its
    file or aggregate limit"; with them removed it validates with the
    expected fingerprint 6dbee66b47a65ebc.

    The default pack is never touched — the lab assets stay there for the
    game session's own lighting tests.
    """
    pack = pack or PACK
    pt = os.path.join(pack, "pack.toml")
    text = open(pt).read()
    blocks = re.split(r"(?m)(?=^\[)", text)
    kept = []
    dropped = []
    for b in blocks:
        m = re.search(r'^descriptor\s*=\s*"([^"]+)"', b, re.M)
        target = m.group(1) if m else ""
        base = os.path.basename(target)
        if ("lab_" in base) or base.endswith("_lab.toml") \
                or "_lab_" in base or base.startswith("lab_"):
            dropped.append(target)
            continue
        kept.append(b)
    if not dropped:
        return
    open(pt, "w").write("".join(kept))
    for rel in dropped:
        path = os.path.join(pack, rel)
        if os.path.exists(path):
            os.remove(path)
    # the assets the dropped descriptors pointed at
    for rel in ("textures/lab_white.png", "textures/lab_flat_normal.png"):
        path = os.path.join(pack, rel)
        if os.path.exists(path):
            os.remove(path)


# --------------------------------------------------------------------------
def clone_pack_skeleton() -> None:
    """Copy default -> stylized: TOMLs only, then swap pack_id."""
    if os.path.exists(PACK):
        shutil.rmtree(PACK)
    os.makedirs(PACK)
    for d in os.listdir(DEFAULT):
        src = os.path.join(DEFAULT, d)
        if os.path.isdir(src):
            shutil.copytree(src, os.path.join(PACK, d))
    pt = os.path.join(PACK, "pack.toml")
    open(pt, "w").write(open(os.path.join(DEFAULT, "pack.toml")).read().replace(
        'pack_id = "ppr_frontier"', 'pack_id = "ppr.stylized"', 1))
    drop_lab_assets()
    # fresh texture images: delete only the pngs the exporter rewrites
    # (terrain albedo/normal/sidecars + backgrounds + showcase). The pack
    # may also carry test-only assets (e.g. the lighting-lab textures)
    # that have no regenerated counterpart — deleting those would strand
    # the descriptors cloned along with them.
    tex = os.path.join(PACK, "textures")
    sidecars = ("_ao", "_cavity", "_fog", "_height", "_roughness",
                "_transmittance", "_wetness", "_material_id", "_emissive",
                "_opacity")
    regen = {f"{n}{s}.png" for n in FAMILY_OF
             for s in ("", "_normal") + sidecars}
    for f in os.listdir(tex):
        if f.endswith(".png") and (f in regen
                                   or f.startswith(("background", "showcase"))):
            os.remove(os.path.join(tex, f))
    # provenance doc (per-pack convention)
    open(os.path.join(PACK, "PROVENANCE.md"), "w").write(
        "# ppr.stylized — generated asset pack\n\n"
        "Generated by the diffusion tileset pipeline in "
        "`/home/bek/Projects/textures` (`ppr_export_stylized.py`), following "
        "the artistic direction of `PPR_env.png`, `PPR_env2.jpg` and "
        "`PPR_env3.jpg`.\n\n"
        "- Terrain albedo/normal: SDXL-Turbo img2img family anchors "
        "(7 canonical + 4 sheet-3 anchor families: muck, refined_carbon, "
        "rusted_ore, halite) retinted to each material's target colour, "
        "seam-blended, de-lit (low-frequency illumination removed and "
        "luminance detail compressed to base colour; lighting is "
        "reconstructed in realtime from the normal/AO/roughness channels), "
        "downscaled to 256x256. Structural technique variety "
        "is applied pre-tint per material (grit / shatter / flakes / "
        "bubbles / billows / glint; pebble is the base family look) with "
        "per-material "
        "parameters and a toroidal domain warp so no two materials share an "
        "anchor pattern; all wrap-safe.\n"
        "- Wear & tear is procedural-first (deterministic scratches, pits, "
        "dust patina, edge chips per material) and only afterwards a GPU "
        "img2img augmentation pass naturalizes the synthetic layers into "
        "final detail. The pass tries 2 seeds per material and keeps the "
        "highest micro-detail candidate, then restores the authored "
        "luminance percentiles, hue/saturation (small drift budget) and "
        "half of the authored mid/high-frequency relief, so diffusion can "
        "add natural structure without recolouring or flattening the tile. "
        "A stable (name + colour + version) cache key makes --no-gpu "
        "re-exports bit-reproducible. The shipped albedo is then de-lit and "
        "contrast-flattened so it holds no baked illumination; normals and "
        "the other PBR sidecars are still derived from the detailed "
        "pre-flatten source.\n"
        "- Ore/crystal identity pass (post-augment, pre-downscale): iconic "
        "chunky crystal shards are composited into metal ores and crystalline "
        "minerals — uranium and autunite vivid green, copper verdigris + "
        "native copper, iron rust-orange, wolframite cold steel-blue, and "
        "gem-grade flat facet planes with sharp seams for the coloured "
        "crystal family — so materials read at a glance even where that is "
        "less geologically literal. Shard/facet relief feeds the derived "
        "normal/height/AO channels; `_opacity` stays keyed to the pre-overlay "
        "albedo.\n"
        "- backgrounds/: diffusion img2img anchored on the default pack "
        "layers, default alpha stencil preserved.\n"
        "- PBR sidecar channels (not registered in pack.toml — the manifest "
        "is near its 64 KiB cap), 10 per terrain material: "
        "`_ao` / `_cavity` / `_fog` / `_height` / `_roughness` (material TOML "
        "roughness plus a per-material variation profile: gems stay glossy, "
        "metals micro-vary, dry terrain stays matte, wet moss sheens) / "
        "`_transmittance` / `_wetness` (all height-derived from one shared "
        "field, so AO matches the shipped height), `_material_id` (a unique "
        "stable identity colour per material), `_emissive` (color "
        "glow) and `_opacity` — the authored tile border in the "
        "marching-squares top-edge language (interior opaque, four-edge "
        "chunky pebble-modulated hard iso-contour with a ~1 px "
        "anti-aliased transition, per ref_crops "
        "s1/s3_ms_top_edge). Each PNG ships a ready "
        "`asset-texture_.._png.toml` descriptor in the same folder; "
        "register later with two manifest lines each when the engine "
        "learns to consume them.\n"
        "- Authored masonry, refined copper/iron/aluminum and glass preserve "
        "their default source structure, without the rock-variation, wear or "
        "augmentation passes. Pigment tinting preserves manufactured surfaces.\n"
        "- Ore roughness and emission follow the source mineral footprint: "
        "glossy/emissive veins over matte non-emitting host rock. The offline "
        "preview uses GGX/Smith/Schlick reflectance. Runtime scalar roughness "
        "is the map average; regional sidecars remain unregistered.\n"
        "- showcase props: relit default pixels (structure-critical).\n"
        "- All TOML descriptors cloned from the default pack; only "
        "`pack.toml pack_id` and material `[appearance].color_rgba` "
        "(texture means) and `[appearance].roughness` (map averages) were edited.\n\n"
        "Reproduce with `.venv/bin/python ppr_export_stylized.py`.\n")


def opacity_qa(names=("sandstone", "limestone", "basalt", "salt")) -> None:
    """Top-edge QA: albedo composited over the void + the alpha mask, for a
    few representative materials (refreshed on every export)."""
    rows = []
    for n in names:
        alb = load_rgb(os.path.join(PACK, "textures", f"{n}.png"))
        op = np.asarray(Image.open(os.path.join(
            PACK, "textures", f"{n}_opacity.png")).convert("L")
        ).astype(np.float32) / 255.0
        cut = alb * op[..., None] + np.array([0.05, 0.06, 0.11],
                                             np.float32) * (1 - op[..., None])
        strip = np.concatenate([
            cut[:56],
            np.full((56, 3, 3), 1.0, np.float32),
            np.repeat(op[:56][..., None], 3, -1)], 1)
        rows.append(np.concatenate(
            [strip, np.ones((3, strip.shape[1], 3), np.float32)], 0))
    img = np.concatenate(rows, 0)
    img = np.asarray(Image.fromarray(
        (np.clip(img, 0, 1) * 255).astype(np.uint8)).resize(
            (img.shape[1] * 3, img.shape[0] * 3), Image.NEAREST))
    Image.fromarray(img).save(os.path.join(OUT, "qa_opacity_topedge.png"))


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--no-gpu", action="store_true",
                    help="reuse output_stylized/anchors; skip model load")
    ap.add_argument("--seed", type=int, default=11)
    ap.add_argument("--aug-candidates", type=int, default=2,
                    help="GPU augment seeds per material; best-detail wins")
    ap.add_argument("--skip-export", action="store_true")
    args = ap.parse_args()
    t0 = time.time()

    os.makedirs(OUT, exist_ok=True)
    if not args.skip_export:
        clone_pack_skeleton()
    if not args.no_gpu:
        from pprlib.quality import load_spec

        build_anchors(
            anchor_root=Path(ANCHORS), cache_root=Path(HERE) / "output_diff/cache",
            background_textures=Path(DEFAULT) / "textures", materials=load_spec()["materials"],
            sampler_factory=lambda: _Sampler(load_ctx(), seamless=True),
        )
    sampler = None
    if not args.no_gpu:
        sampler = _Sampler(load_ctx(), seamless=True)

    if args.skip_export:
        return
    mats_dir = os.path.join(DEFAULT, "materials")
    report = {"materials": [], "backgrounds": [], "showcase": [],
              "runtime_sec": 0}
    for f in sorted(os.listdir(mats_dir)):
        if not f.startswith("asset-material_"):
            continue
        name = f[len("asset-material_"):-len(".toml")]
        if name.startswith("showcase_"):
            continue
        if name not in FAMILY_OF:
            # The game session may drop test-only materials into the
            # default pack (e.g. the lighting-lab assets): the exporter
            # synthesises terrain only, so leave their cloned
            # descriptors/textures untouched instead of KeyError-ing.
            continue
        info = export_material(name, os.path.join(mats_dir, f),
                               sampler=sampler,
                               aug_candidates=args.aug_candidates)
        report["materials"].append(info)
    del sampler
    write_shading_report()
    for f in sorted(os.listdir(os.path.join(DEFAULT, "textures"))):
        base, ext = os.path.splitext(f)
        if ext != ".png" or "_normal" in base:
            continue
        if base.startswith("background"):
            report["backgrounds"].append(export_background(base))
        elif base.startswith("showcase"):
            report["showcase"].append(export_showcase(base))
    # missing showcase normal? default has them; ensured above.

    # rewrite material color_rgba from generated texture means
    for info in report["materials"]:
        p = os.path.join(PACK, "materials", f"asset-material_{info['material']}.toml")
        t = open(p).read()
        r, g, b = info["mean_rgb"]
        rgba = f"{r:02X}{g:02X}{b:02X}FF"
        # The runtime currently reads a scalar roughness. Keep it in sync
        # with the regional sidecar's average while preserving the full map
        # for consumers (including the preview) that support regional gloss.
        # The gems are the exception: their map is bimodal (a polished
        # crystal in a matte rock), so its MEAN describes neither, and the
        # engine would ship a diamond as rough. The game's own declared
        # roughness stands for them.
        if info["material"] not in GEM_SET:
            t = re.sub(r"(?m)^roughness = [0-9.]+$",
                       f"roughness = {info['surface_roughness']:.4f}", t,
                       count=1)
        if "color_rgba" in t:
            t = re.sub(r'color_rgba = "[0-9A-F]{8}"',
                       lambda m: f'color_rgba = "{rgba}"', t, count=1)
            open(p, "w").write(t)

    # QA strip
    names = [i["material"] for i in report["materials"]]
    tiles = []
    for n in names:
        im = Image.open(os.path.join(PACK, "textures", f"{n}.png"))
        tiles.append(np.asarray(im.convert("RGB")))
    rows = [np.hstack(tiles[i:i + 10])
            for i in range(0, len(tiles), 10) if tiles[i:i + 10]]
    width = max(r.shape[1] for r in rows)
    rows = [np.pad(r, ((0, 0), (0, width - r.shape[1]), (0, 0)), constant_values=32)
            for r in rows]
    Image.fromarray(np.vstack(rows)).save(os.path.join(OUT, "qa_sheet.png"))

    # PBR sidecar QA: all 10 sidecar channels per sampled material row
    sample = [n for n in
              ["sandstone", "clay", "crystal", "water", "magma", "iron_ore",
               "salt", "snow"]
              if n in names]
    sidecars = ["_ao", "_cavity", "_fog", "_height", "_roughness",
                "_transmittance", "_wetness", "_material_id", "_emissive",
                "_opacity"]
    chans = []
    for n in sample:
        strip = np.hstack([
            np.asarray(Image.open(os.path.join(
                PACK, "textures", f"{n}{s}.png")).convert("RGB"))
            for s in sidecars])
        label = np.full((36, strip.shape[1], 3), 24, np.uint8)
        chans.append(label)
        chans.append(strip)
    Image.fromarray(np.vstack(chans)).save(os.path.join(OUT, "qa_channels.png"))
    opacity_qa()

    report["counts"] = {"materials": len(names),
                        "backgrounds": len(report["backgrounds"]),
                        "showcase": len(report["showcase"]),
                        "pbr_channels": len(names) * 10}
    report["runtime_sec"] = round(time.time() - t0, 1)
    json.dump(report, open(os.path.join(OUT, "manifest.json"), "w"), indent=2)
    print(f"stylized pack ready: {PACK} ({report['counts']}) in "
          f"{report['runtime_sec']}s — validate with app.game "
          f"--validate-worldgen --worldgen-root={PACK}")


if __name__ == "__main__":
    main()
