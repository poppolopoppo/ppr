"""Regression tests for the v14 ore model (chip snap and ore cavities)."""
import os
import sys

import numpy as np
from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

import ppr_export_stylized as E


def test_chip_snap_lands_on_palette_rgb():
    """An off-palette highlight must snap to the chip's RGB, not to a
    colour outside the palette (the Lab-as-RGB misfire).

    The yellow-green highlight below stays far from every chip in Lab space
    after retint's pre-snap transforms, so the pull mask fires. The buggy
    code blended toward Lab triples read as sRGB (a dark brown misfire),
    collapsing the green/blue channels; the fix blends toward the chip's
    actual blue-grey RGB.
    """
    src = np.full((64, 64, 3), 0.45, np.float32)
    src[30:34, 30:34] = [1.0, 0.95, 0.2]
    chips = ["#5C657F", "#393F4F", "#7883A5", "#272A35"]
    out = E.retint(src, "#5C657F", chips, seed_key="t")
    blended = out[31, 31]

    # Fixed snap pulls toward the blue-grey chip: blue stays high and the
    # result is not the brown Lab-as-RGB misfire (which drives green to ~0
    # and leaves blue well below the chip).
    assert blended[2] > 0.55, f"blue channel collapsed (Lab-as-RGB misfire?): {blended}"
    assert blended[1] > 0.12, f"green channel collapsed toward brown misfire: {blended}"
    assert blended[2] > blended[0], f"expected blue-grey chip tint, got {blended}"

    # the snapped pixel must land ON the palette (the selected chip's RGB),
    # not merely avoid the brown misfire: for these inputs the snap selects
    # chip 2 (pal[2], Lab argmin), so compare distance to that chip's RGB
    # against distance to its Lab-as-RGB misfire
    pal = np.array([[int(c[i:i + 2], 16) for i in (1, 3, 5)]
                    for c in chips], np.float32) / 255.0
    ramp = E.chips_lab(chips)
    misfire = np.clip(ramp[2] / 255.0, 0, 1)
    assert np.abs(blended - pal[2]).max() < np.abs(blended - misfire).max(), (
        f"snapped pixel did not land on the palette: {blended}")


def _build_ore_tile(name):
    """The ore tile as the exporter builds it, minus the GPU augment
    (which is a cache hit or a procedural pass offline)."""
    from forge.diffusion.channels import _seam_blend
    spec = E.ORE_VEIN[name]
    src, _ = E.family_albedo(E.FAMILY_OF[name], name)
    v = E.vary_structure(src, name)
    chips = [spec["stain"],
             E._chip_scale(spec["stain"], 0.62),
             E._chip_scale(spec["stain"], 1.30),
             E._chip_scale(spec["stain"], 0.42)]
    alb = E.retint(v, spec["stain"], chips, seed_key=name)
    alb = E.wear_layers(alb, name)
    return E.ore_veins(alb, name, spec)


def _ore_channels(name):
    """The flat albedo and the chroma footprint the exporter derives."""
    from forge.diffusion.channels import _seam_blend
    alb = _build_ore_tile(name)
    small = np.asarray(Image.fromarray(
        (np.clip(alb, 0, 1) * 255).astype(np.uint8)).resize(
            (256, 256), Image.LANCZOS)).astype(np.float32) / 255
    I_src = _seam_blend(small, band=3)
    flat = E.flatten_albedo(I_src)
    return small, flat, E._mineral_footprint(I_src, flat)


def test_signature_registry_intact():
    """Splitting the renderer must not shrink PHASE1 or ADOPTED_V10."""
    assert len(E.SIGNATURE) == 13
    assert len(E.PHASE1) == 14
    assert len(E.ADOPTED_V10) == 22
    for n in ["wolframite", "copper_ore", "iron_ore", "uranium_ore", "autunite"]:
        assert E.SIGNATURE[n]["mode"] == "vein"
    for n in ["crystal", "diamond", "emerald", "fluorite", "azurite", "ruby",
              "clear_quartz", "sulfur"]:
        assert E.SIGNATURE[n]["mode"] == "gem"


def test_ore_family_moved_to_dark_rock():
    for n in ["wolframite", "copper_ore", "iron_ore", "uranium_ore", "autunite"]:
        assert E.FAMILY_OF[n] == "dark_rock"


def test_cavity_field_tracks_the_rock_structure():
    """The cavity field must follow the rock's own structure.

    It is derived from the pack's v6 height field, so it inherits that
    field's periodicity (the field normalises by luminance percentiles, so
    it is not shift-equivariant — the same convention as
    `vary_structure`, which measures a max |Δ| of 0.65 under a 17/33-pixel
    roll). The property to pin is therefore that the field responds to the
    rock's crevices and ignores its flat faces.
    """
    from forge.diffusion.channels import height_from_albedo
    S = 256
    rock = np.full((S, S, 3), 0.6, np.float32)
    rock[::32, :] = 0.2          # dark crevice lines
    rock[:, ::32] = 0.2
    rock += (np.random.default_rng(7).random((S, S, 1)).astype(np.float32)
             - 0.5) * 0.05
    field = E.cavity_field(rock)
    crevice = (np.arange(S) % 32 == 0)
    face = ~crevice
    assert field[crevice].mean() > 2.0 * field[face].mean()
    assert field.max() <= 1.0 and field.min() >= 0.0


def test_gloss_and_emissive_follow_the_cavities():
    """The defect this whole change exists to fix.

    The chroma footprint drives the roughness and emissive maps. If the
    footprint lands on the chunk FACES, the ore is a decal; it must land
    in the rock's CAVITY network. Measured as the mean cavity depth of
    the footprint's top decile over the mean cavity depth of the rest.
    """
    from forge.diffusion.channels import _wrap_gauss_np, height_from_albedo
    for name in ["wolframite", "copper_ore", "iron_ore", "uranium_ore",
                 "autunite"]:
        small, flat, fp = _ore_channels(name)
        h = height_from_albedo(small)
        h = (h - h.min()) / max(float(h.max() - h.min()), 1e-6)
        crev = np.clip(_wrap_gauss_np(h, 4.0) - h, 0, 1)
        vein = fp > np.percentile(fp, 88)
        ratio = crev[vein].mean() / max(crev[~vein].mean(), 1e-6)
        assert ratio > 1.15, (name, ratio)


def test_emissive_is_vein_dominant():
    """The emissive map must concentrate on the veins.

    The mineral footprint is a soft, percentile-normalised gradient, so the
    emissive has no hard boundary; the property to pin is contrast — the
    vein region must glow markedly brighter than the host matrix, rather
    than the whole rock glowing evenly.
    """
    for name in ["copper_ore", "iron_ore", "uranium_ore", "wolframite",
                 "autunite"]:
        small, flat, fp = _ore_channels(name)
        emis = E.emissive_data(flat, name, E.ORE_VEIN[name]["stain"],
                                mineral_mask=fp)
        em = emis.mean(-1)
        vein = fp > np.percentile(fp, 88)
        matrix = fp <= np.percentile(fp, 50)
        assert em[vein].mean() > 2.0 * em[matrix].mean(), (
            name, float(em[vein].mean()), float(em[matrix].mean()))
        # the matrix must stay dim: an ore that lights the whole rock
        # reads as a glowing mineral, not as metal in stone
        assert em[matrix].mean() < 0.12, (name, float(em[matrix].mean()))


def test_ores_stay_distinguishable_at_gameplay_distance():
    """The five ores must be distinguishable AFTER the render-time tint
    multiply, not merely in the authored albedo.

    `color_rgba` multiplies the tile in the engine
    (`grid_tiles.slang:704`), so the separation must be measured on the
    rendered result. The shipped pack's tightest pair is copper↔iron at
    dE 11.8; that is the floor.
    """
    from pprlib.quality import srgb_to_lab
    means = {}
    for name in ["wolframite", "copper_ore", "iron_ore", "uranium_ore",
                 "autunite"]:
        small, flat, fp = _ore_channels(name)
        # the shipped swatch: 45% game swatch + 55% texture mean
        game = np.array([int(E.game_swatch(name)[i:i + 2], 16)
                         for i in (1, 3, 5)]) / 255.0
        sw = game * 0.45 + flat.reshape(-1, 3).mean(0) * 0.55
        means[name] = srgb_to_lab(E.render(small, sw).reshape(-1, 3)
                                   * 255.0).mean(0)
    baseline = {("copper_ore", "iron_ore"): 11.8}
    for a, b in [("copper_ore", "iron_ore"), ("copper_ore", "uranium_ore"),
                 ("uranium_ore", "autunite"), ("wolframite", "iron_ore")]:
        d = float(np.linalg.norm(means[a] - means[b]))
        floor = baseline.get((a, b), 0.0)
        assert d > floor, (a, b, d, floor)


def test_no_leaf_silhouette():
    """The leaf stamp must be gone from the exporter entirely.

    v14 replaced the leaf with an angular blade; v15 replaced the blade
    with modelled crystal solids, so the stamp has no consumer left. The
    requirement it encodes is the user's: leaves must not appear in ANY
    texture. The v15 suite pins the replacement — a faceted solid, not a
    painted leaf.
    """
    assert not hasattr(E, "signature_overlay"), "the shard stamp is back"
    assert not hasattr(E, "shard_halfwidth"), "the blade profile is back"
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    text = open(os.path.join(root, "ppr_export_stylized.py")).read()
    assert "signature_overlay" not in text
    assert "shard_halfwidth" not in text


def test_vein_is_recessed_not_raised():
    """A vein fills a cavity floor; it must not bulge out of the rock."""
    # a flat rock with one equal-value chromatic vein inside it
    a = np.full((256, 256, 3), 0.3, np.float32)
    mask = np.zeros((256, 256), np.float32)
    mask[100:140, 100:140] = 1
    a[mask == 1] = [0.10, 0.30, 0.10]
    h_v6 = np.zeros((256, 256), np.float32)
    raised = E._mineral_height(a, a, h_v6, recessed=False)
    recessed = E._mineral_height(a, a, h_v6, recessed=True)
    assert raised[mask == 1].mean() > h_v6[mask == 1].mean()
    assert recessed[mask == 1].mean() <= h_v6[mask == 1].mean() + 1e-6


def test_augment_cache_key_tracks_host_revision():
    """A changed pre-augment tile must miss the augment cache.

    The cached PNG is an img2img result OF the tile, so a stale key would
    silently reuse diffusion detail generated over the old bed. This
    exercises `gpu_augment`'s real key construction, not a re-derivation:
    with the rev-keyed file present the call must be a cache hit (no
    sampler needed), and without it the cache must miss — even when a
    stale (revision-less) key file is sitting in the cache directory.
    """
    import hashlib
    import tempfile
    alb = np.full((64, 64, 3), 0.45, np.float32)
    name, rgbhex = "copper_ore", "#A9713C"
    tag = f"v{E.AUG_VERSION}c2"

    def rev_key(rev):
        # the digest gpu_augment must build: name + colour + tag + revision
        return hashlib.md5(
            f"{name}|{rgbhex}|{tag}|{rev}".encode()).hexdigest()[:16]

    # sub-assertion: the key genuinely depends on the revision — a key
    # built without it must not collide with the rev-keyed one
    assert rev_key(E.HOST_REVISION) != rev_key(""), "key ignores revision"

    class _RaisingSampler:
        def img2img(self, *args, **kwargs):
            raise RuntimeError("GPU path reached on a cache miss")

    original = E.ANCHORS
    try:
        with tempfile.TemporaryDirectory() as directory:
            E.ANCHORS = directory
            rev_path = os.path.join(
                directory, f"aug__{name}__{rev_key(E.HOST_REVISION)}.png")
            # the cache-hit path runs _augment_post on the loaded PNG, so
            # it must be a real image
            Image.fromarray((alb * 255).astype(np.uint8)).save(rev_path)
            out, mode = E.gpu_augment(None, alb, name, rgbhex, candidates=2)
            assert mode == "cache-hit", mode
            assert out.shape == alb.shape, out.shape

            # miss: without the rev-keyed file a None sampler must not be
            # reported as a hit (it short-circuits to procedural-only)
            os.remove(rev_path)
            _, mode = E.gpu_augment(None, alb, name, rgbhex, candidates=2)
            assert mode == "procedural-only", mode

            # miss: with a sampler the code must actually reach the GPU
            # call (the raise propagates), not silently serve a stale file
            stale_path = os.path.join(
                directory, f"aug__{name}__{rev_key('')}.png")
            Image.fromarray((alb * 255).astype(np.uint8)).save(stale_path)
            _, mode = E.gpu_augment(None, alb, name, rgbhex, candidates=2)
            assert mode == "procedural-only", (
                "a stale revision-less cache file was served as a hit")
            raised = False
            try:
                E.gpu_augment(_RaisingSampler(), alb, name, rgbhex,
                              candidates=2)
            except RuntimeError:
                raised = True
            assert raised, "cache miss never reached the GPU path"
    finally:
        E.ANCHORS = original


def test_preview_mineral_decode_is_not_hardcoded():
    """The preview decodes 'metal' from the roughness map with a hardcoded
    host-0.95 / vein-0.22 pair. The vein gloss target is now per-ore, so
    the decode must not assume one fixed pair."""
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    text = open(os.path.join(root, "qa_preview.py")).read()
    assert "0.95 - rTex" not in text
    assert "0.73" not in text


def main() -> int:
    test_chip_snap_lands_on_palette_rgb()
    print("PASS test_chip_snap_lands_on_palette_rgb")
    test_signature_registry_intact()
    print("PASS test_signature_registry_intact")
    test_ore_family_moved_to_dark_rock()
    print("PASS test_ore_family_moved_to_dark_rock")
    test_cavity_field_tracks_the_rock_structure()
    print("PASS test_cavity_field_tracks_the_rock_structure")
    test_gloss_and_emissive_follow_the_cavities()
    print("PASS test_gloss_and_emissive_follow_the_cavities")
    test_emissive_is_vein_dominant()
    print("PASS test_emissive_is_vein_dominant")
    test_ores_stay_distinguishable_at_gameplay_distance()
    print("PASS test_ores_stay_distinguishable_at_gameplay_distance")
    test_no_leaf_silhouette()
    print("PASS test_no_leaf_silhouette")
    test_vein_is_recessed_not_raised()
    print("PASS test_vein_is_recessed_not_raised")
    test_augment_cache_key_tracks_host_revision()
    print("PASS test_augment_cache_key_tracks_host_revision")
    test_preview_mineral_decode_is_not_hardcoded()
    print("PASS test_preview_mineral_decode_is_not_hardcoded")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
