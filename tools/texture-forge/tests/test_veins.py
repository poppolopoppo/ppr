from functools import lru_cache
from pathlib import Path

import numpy as np

from forge.channels import render
from forge.channels.height import ADOPTED_V10, PHASE1
from forge.diffusion import GenerationContext, GenerationMode
from forge.diffusion.channels import _wrap_gauss_np, height_from_albedo
from forge.generation import prepare_terrain
from forge.structure import FAMILY_OF
from forge.veins import ORE_VEIN, SIGNATURE, cavity_field, ore_veins


def test_signature_registry_intact():
    """Splitting the renderer must not shrink PHASE1 or ADOPTED_V10."""
    assert len(SIGNATURE) == 13
    assert len(PHASE1) == 14
    assert len(ADOPTED_V10) == 22
    for n in ["wolframite", "copper_ore", "iron_ore", "uranium_ore", "autunite"]:
        assert SIGNATURE[n]["mode"] == "vein"
    for n in ["crystal", "diamond", "emerald", "fluorite", "azurite", "ruby",
              "clear_quartz", "sulfur"]:
        assert SIGNATURE[n]["mode"] == "gem"


def test_ore_family_moved_to_dark_rock():
    for n in ["wolframite", "copper_ore", "iron_ore", "uranium_ore", "autunite"]:
        assert FAMILY_OF[n] == "dark_rock"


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
    field = cavity_field(rock)
    crevice = (np.arange(S) % 32 == 0)
    face = ~crevice
    assert field[crevice].mean() > 2.0 * field[face].mean()
    assert field.max() <= 1.0 and field.min() >= 0.0


def test_ore_veins_return_the_painted_footprint():
    """The channel writers must use the vein mask that was painted, not a
    saturation threshold that picks up unrelated bright rock."""
    alb = np.full((128, 128, 3), 0.35, np.float32)
    alb[..., 1] += 0.05 * np.sin(np.linspace(0, 60, 128))[None, :]
    name = "wolframite"
    a1 = ore_veins(alb, name, ORE_VEIN[name])
    a2, m = ore_veins(alb, name, ORE_VEIN[name], return_mask=True)
    assert np.array_equal(a1, a2), "return_mask changed the albedo"
    assert m.shape == alb.shape[:2]
    assert m.min() >= 0.0 and m.max() <= 1.0
    assert 0.01 < m.mean() < 0.99, float(m.mean())


def test_gloss_and_emissive_follow_the_cavities():
    from forge.channels import PlaneContext

    rock = np.full((256, 256, 3), 0.6, np.float32)
    rock[::16, :] = 0.2
    rock[:, ::16] = 0.2
    name = "copper_ore"
    pixels, mask = ore_veins(rock, name, ORE_VEIN[name], return_mask=True)
    vein = mask > np.percentile(mask, 90)
    host = mask <= np.percentile(mask, 50)
    cavities = cavity_field(rock)
    assert cavities[vein].mean() > 1.15 * cavities[host].mean()

    terrain = PlaneContext(pixels, height_from_albedo(pixels), name, ORE_VEIN[name]["stain"], 256,
                           mineral_mask=mask)
    roughness = render("roughness", terrain)
    emissive = render("emissive", terrain)
    assert roughness[vein].mean() < roughness[host].mean()
    assert emissive[vein].mean() > emissive[host].mean()


def test_emissive_is_vein_dominant():
    for name, spec in ORE_VEIN.items():
        terrain = prepare_terrain(GenerationContext(name), GenerationMode.procedural, target_hex=spec["stain"],
                                  roughness=0.8, normal_depth=0.235)
        mask = terrain.mineral_mask
        emissive = render("emissive", terrain) / 255
        vein = emissive[mask > np.percentile(mask, 88)].mean()
        matrix = emissive[mask <= np.percentile(mask, 50)].mean()
        assert vein > 2.0 * matrix, name
        assert matrix < 0.12, name


def test_preview_mineral_decode_is_not_hardcoded():
    text = (Path(__file__).resolve().parents[1] / "forge/qa/preview.py").read_text()
    assert "0.95 - rTex" not in text
    assert "0.73" not in text
