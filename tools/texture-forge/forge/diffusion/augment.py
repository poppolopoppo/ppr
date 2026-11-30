"""Diffusion material augmentation."""

import numpy as np

from ..anchors import NEW_FAMILIES, SUBJECTS
from ..color import hsv, hsv_merge
from ..gems import GEM_SET, GEM_SPEC
from ..structure import FAMILY_OF, h32
from .prompting import NEGATIVE, colour_words
from .sampler import stable_seed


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

AUG_STYLE = "seamless stylized game texture"

# The seed-11 production Turbo comparison found that the first sample already
# produced byte-identical maps for these stems.
REVIEWED_TURBO_SEED = 11
SINGLE_TURBO_CANDIDATE = frozenset({
    "algae", "anhydrite", "ash", "autunite", "basalt", "bedrock", "brine",
    "chlorine", "clay", "conglomerate", "copper_ore", "crystal", "diamond",
    "dirt", "dolomite", "fluorite", "gneiss", "granite", "gypsum", "ice",
    "iron_ore", "laterite", "limestone", "magma", "polluted_water", "pumice",
    "regolith", "ruby", "sandstone", "shale", "slime", "steam", "tuff", "uranium_ore",
})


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


def diffuse_augmentation(sampler, alb: np.ndarray, name: str, rgbhex: str, *,
                         steps: int, guidance: float, strength: float,
                         candidates: int = 2, seed: int | None = None) -> np.ndarray:
    """Return the winning img2img result after luminance and chroma restoration."""
    fam = FAMILY_OF.get(name, name)
    subject = NEW_FAMILIES[fam]["subject"] if fam in NEW_FAMILIES else \
        SUBJECTS.get(fam, SUBJECTS["sediment"])
    detail = AUG_DETAIL.get(fam, AUG_DETAIL["sediment"])
    if name in GEM_SET:
        # the diffusion must see the CRYSTALS it is adding detail to: the
        # prompt names the gem's own saturated colour, not the dark host
        # tint, or the model pulls the crystals toward the rock
        subject = "faceted crystal clusters in dark rock"
        detail = "crystal cleavage planes, mineral speckle"
        words = colour_words(GEM_SPEC[name]["palette"][1])
    else:
        words = colour_words(rgbhex)

    # Keep the feature near the start of both SDXL text encoders' token window.
    prompt = f"{detail}, {subject}, {words} palette, {AUG_STYLE}"
    src = (np.clip(alb, 0, 1) * 255).astype(np.uint8)
    best, best_score = None, -np.inf
    count = max(1, int(candidates))
    for k in range(count):
        sample_seed = (0xADEC0DE + h32(name) + k * 0x9E37 if seed is None
                       else stable_seed(name, "augment", k, seed))
        raw = sampler.img2img([prompt], src.astype(np.float32) / 255.0, alb.shape[0],
                              [sample_seed], steps, guidance, strength, NEGATIVE)[0]
        processed = _augment_post(raw, alb)
        if count == 1:
            return processed

        score = _augment_score(processed, alb)
        if best is None or score > best_score:
            best, best_score = processed, score
    return best
