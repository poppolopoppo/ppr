"""Diffusion material augmentation and its explicit preview cache key."""

import hashlib
from pathlib import Path

import numpy as np

from ..anchors import NEW_FAMILIES, SUBJECTS
from ..color import hsv, hsv_merge
from ..gems import GEM_SET, GEM_SPEC
from ..structure import FAMILY_OF, h32
from .prompting import NEGATIVE, colour_words
from .revision import cache_revision
from .sampler import stable_seed


# v4: the periodicity and authored-resize work revised the augmentation method
# itself, so results produced by the v3 pipeline must not be reused.
# v5: the turbo profile moved from 3 steps / guidance 0.7 to 4 steps / 1.0.
AUG_VERSION = 5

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
# v16: the periodicity fixes and the authored-base resize changed the
# pre-augment bed again, so entries over the previous bed are stale.
HOST_REVISION = 13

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


def _augment_score(post: np.ndarray, alb: np.ndarray) -> float:
    """Candidate quality: detail gain MINUS grain and hue-drift penalties.

    A pure high-pass ratio rewards more texture of any kind: grain, damaged
    silhouettes and family cross-talk all score as "detail". The penalties
    are deliberately gentle — they only break ties between candidates, they
    do not reject a material's whole augment.
    """
    from forge.diffusion.channels import _lum, _wrap_gauss_np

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
       the diffusion pass naturalizes the grain without flattening it.
    """
    from forge.diffusion.channels import _lum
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
    from forge.diffusion.channels import _wrap_gauss_np
    l_out = _lum(out)
    fine = _lum(alb) - _wrap_gauss_np(_lum(alb), 4.0)
    l_new = np.clip(l_out + 0.5 * fine, 1e-3, 1.0)
    out = np.clip(out * (l_new / np.maximum(l_out, 1e-3))[..., None], 0, 1)
    return out.astype(np.float32)


def augmentation_cache_path(root: Path, name: str, rgbhex: str, candidates: int = 2) -> Path:
    tag = f"v{AUG_VERSION}c{int(candidates)}"
    key = hashlib.md5(f"{name}|{rgbhex}|{tag}|{HOST_REVISION}".encode()).hexdigest()[:16]
    revision = cache_revision("augment", AUG_VERSION)
    return root / f"aug__{name}__{revision}__{key}.png"


def diffuse_augmentation(sampler, alb: np.ndarray, name: str, rgbhex: str, *,
                         steps: int, guidance: float, strength: float,
                         candidates: int = 2, seed: int | None = None) -> np.ndarray:
    """Return the best fresh img2img result before luminance/chroma restoration."""
    fam = FAMILY_OF.get(name, name)
    subject = NEW_FAMILIES[fam]["subject"] if fam in NEW_FAMILIES else \
        SUBJECTS.get(fam, SUBJECTS["sediment"])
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
        sample_seed = (0xADEC0DE + h32(name) + k * 0x9E37 if seed is None
                       else stable_seed(name, "augment", k, seed))
        raw = sampler.img2img([prompt], src.astype(np.float32) / 255.0, alb.shape[0],
                              [sample_seed], steps, guidance, strength, NEGATIVE)[0]
        score = _augment_score(_augment_post(raw, alb), alb)
        if best is None or score > best_score:
            best, best_score = raw, score
    return best
