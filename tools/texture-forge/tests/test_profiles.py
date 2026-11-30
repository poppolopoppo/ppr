"""Model profiles, their schedules, and the pre-finish anchor record."""

import hashlib
import json
from pathlib import Path

import numpy as np
import pytest
from PIL import Image

from forge import cli
from forge.anchors import anchor_strength, background_rgb, build_anchors
from forge.diffusion import GenerationContext, GenerationMode, generate
from forge.diffusion.models import (
    DEFAULT_PROFILE,
    MODEL_PROFILES,
    _verify_components,
    profile_of,
)


def test_profile_defaults_match_the_current_literals():
    turbo = MODEL_PROFILES["turbo"]
    assert (turbo.steps, turbo.guidance) == (4, 1.0)
    assert (turbo.anchor_strength, turbo.custom_strength, turbo.augment_strength) == (0.35, 0.55, 0.38)
    assert turbo.repo == "stabilityai/sdxl-turbo"
    assert len(turbo.revision) == 40 and turbo.weights
    assert turbo.weights == {
        "text_encoder/model.fp16.safetensors":
            "660c6f5b1abae9dc498ac2d21e1347d2abdb0cf6c0c0c8576cd796491d9a6cdd",
        "text_encoder_2/model.fp16.safetensors":
            "ec310df2af79c318e24d20511b601a591ca8cd4f1fce1d8dff822a356bcdb1f4",
        "unet/diffusion_pytorch_model.fp16.safetensors":
            "48fa46161a745f48d4054df3fe13804ee255486bca893403b60373c188fd1bdb",
        "vae/diffusion_pytorch_model.fp16.safetensors":
            "02ee4bd18e5d16e7fe5fc5b85b4aefa2cba6db28897f674226c9d6ddd2f34f06",
    }

    base = MODEL_PROFILES["sdxl-base"]
    assert (base.steps, base.guidance) == (24, 4.0)
    assert (base.anchor_strength, base.custom_strength, base.augment_strength) == (0.35, 0.55, 0.38)
    assert base.repo == "stabilityai/stable-diffusion-xl-base-1.0"
    assert len(base.revision) == 40 and base.weights is None

    assert profile_of(None) is turbo and profile_of(DEFAULT_PROFILE) is turbo
    with pytest.raises(ValueError, match="unknown model profile"):
        profile_of("midjourney")


def test_turbo_record_links_the_licence_at_the_model_revision():
    licence = MODEL_PROFILES["turbo"].record()["licence"]
    assert licence["name"] == "Stability AI Community License Agreement (July 5, 2024)"
    assert licence["url"] == (
        "https://huggingface.co/stabilityai/sdxl-turbo/blob/71153311d3dbb46851df1931d3ca6e939de83304/LICENSE.md"
    )


def test_sdxl_base_profile_is_untouched():
    base = MODEL_PROFILES["sdxl-base"]
    assert (base.steps, base.guidance) == (24, 4.0)
    assert (base.anchor_strength, base.custom_strength, base.augment_strength) == (0.35, 0.55, 0.38)
    assert base.revision == "462165984030d82259a11f4367a4eed129e94a7b"
    assert base.weights is None


def test_anchor_strength_keeps_the_derived_family_bump():
    assert anchor_strength(MODEL_PROFILES["turbo"], "sediment") == 0.35
    assert anchor_strength(MODEL_PROFILES["turbo"], "refined_carbon") == 0.55
    assert anchor_strength(MODEL_PROFILES["sdxl-base"], "cavern") == 0.35


def test_build_anchors_passes_the_schedule_to_the_sampler(monkeypatch):
    calls = []

    def fake_sample(sampler, prompts, negative, material, size, seed, steps,
                    guidance, strength, init, n_images=5, batch_cap=1, indices=None):
        calls.append({"steps": steps, "guidance": guidance, "strength": strength,
                      "init": init.shape})
        return np.zeros((n_images, size, size, 3), np.float32)

    monkeypatch.setattr("forge.diffusion.sampler.sample_variants", fake_sample)
    entry = {"luminance_p": [10, 20, 30]}
    reference = {"materials": {"sediment": entry, "refined_carbon": entry}}

    build_anchors(object(), reference, "sediment", 32, 11, steps=24, guidance=4.0, strength=0.35)
    build_anchors(object(), reference, "refined_carbon", 32, 11, steps=24, guidance=4.0, strength=0.55)

    assert [(call["steps"], call["guidance"], call["strength"]) for call in calls] == [
        (24, 4.0, 0.35), (24, 4.0, 0.55)]
    assert calls[0]["init"] == (32, 32, 3)


def test_generate_resolves_profile_then_run_overrides(monkeypatch):
    seen = []

    def fake_build(sampler, reference, family, size, seed, *, steps, guidance, strength, indices):
        seen.append((family, steps, guidance, strength))
        return np.full((len(indices), size, size, 3), 0.5, np.float32)

    monkeypatch.setattr("forge.diffusion.modes.build_anchors", fake_build)
    base = MODEL_PROFILES["sdxl-base"]

    profile_ctx = GenerationContext("basalt", size=16, sampler=object(), reference={}, profile=base)
    generate(profile_ctx, GenerationMode.diffusion)

    override_ctx = GenerationContext("granite", size=16, sampler=object(), reference={}, profile=base,
                                     steps=4, guidance=1.0, strength=0.2)
    generate(override_ctx, GenerationMode.diffusion)

    # basalt -> dark_rock, granite -> dark_rock: the profile's schedule, then the override
    assert seen == [("dark_rock", 24, 4.0, 0.35), ("dark_rock", 4, 1.0, 0.2)]


def test_background_rgb_passes_the_schedule_to_the_sampler():
    class Sampler:
        def __init__(self):
            self.calls = []

        def txt2img(self, prompts, size, seeds, steps, guidance, negative):
            self.calls.append((steps, guidance, len(seeds)))
            return np.full((1, size, size, 3), 0.5, np.float32)

    sampler = Sampler()
    background_rgb(sampler, "background_frontier_distant", seed=11, steps=24, guidance=4.0)

    assert sampler.calls == [(24, 4.0, 1)]


def test_augmentation_uses_the_profile_schedule():
    from forge.generation import _augment

    class Sampler:
        def __init__(self):
            self.calls = []

        def img2img(self, prompts, init, size, seeds, steps, guidance, strength, negative):
            self.calls.append((steps, guidance, strength))
            return np.full((1, size, size, 3), 0.5, np.float32)

    sampler = Sampler()
    ctx = GenerationContext("basalt", size=64, sampler=sampler, reference={},
                            profile=MODEL_PROFILES["sdxl-base"])
    rgb = np.clip(np.random.default_rng(0).normal(0.5, 0.1, (64, 64, 3)), 0, 1).astype(np.float32)

    _augment(ctx, GenerationMode.diffusion, rgb, "#808080")

    assert set(sampler.calls) == {(24, 4.0, 0.38)}


@pytest.mark.parametrize(("stem", "seed", "override", "seeds"), [
    ("gneiss", 11, None, [1251935590]),
    ("gneiss", 11, 3, [1251935590, 1491714916]),
    ("gneiss", 12, None, [391216828, 1950746553]),
    ("snow", 11, None, [1013999684, 2107074360]),
])
def test_turbo_terrain_uses_reviewed_candidate_budget(stem, seed, override, seeds):
    from forge.generation import _augment

    class Sampler:
        def __init__(self):
            self.seeds = []

        def img2img(self, prompts, init, size, seeds, steps, guidance, strength, negative):
            self.seeds.extend(seeds)
            return np.full((1, size, size, 3), 0.5, np.float32)

    sampler = Sampler()
    ctx = GenerationContext(stem, size=8, seed=seed, sampler=sampler, steps=override)
    rgb = np.full((8, 8, 3), 0.5, np.float32)

    _augment(ctx, GenerationMode.diffusion, rgb, "#808080")

    assert sampler.seeds == seeds


def test_save_raw_writes_the_pre_finish_anchor_and_record(fixture_pack):
    repo = fixture_pack.parent
    raw = repo / "raw"
    generated = repo / "generated"

    assert cli.main(["generate", "--repo-root", str(repo), "--pack-root", str(fixture_pack),
                     "--output-dir", str(generated), "--material", "glow_rock",
                     "--mode", "procedural", "--save-raw", str(raw)]) == 0

    with Image.open(raw / "stone.png") as anchor, Image.open(generated / "textures/stone.png") as finished:
        # the anchor is generated at the diffusion size; the finished tile is flattened to TEX_SIZE
        assert anchor.size == (512, 512) and finished.size == (256, 256)
        assert anchor.tobytes() != finished.tobytes()      # the finish is not the anchor

    record = json.loads((raw / "stone.json").read_text())
    assert {
        "stem": "stone", "family": "stone", "model_profile": "turbo",
        "repo": "stabilityai/sdxl-turbo", "revision": MODEL_PROFILES["turbo"].revision,
        "steps": 4, "guidance": 1.0, "strength": 0.35, "seed": 11,
    }.items() <= record.items()
    generation = json.loads((generated / "generation.json").read_text())
    assert record["mode"] == "procedural"
    assert record["recipe_sha256"] == generation["recipe_sha256"]
    assert record["environment"] == generation["environment"]
    assert record["model"] == generation["model"]
    assert record["sha256"] == hashlib.sha256((raw / "stone.png").read_bytes()).hexdigest()


def test_base_profile_records_component_hashes_without_a_pin(tmp_path):
    from hashlib import sha256

    from forge.diffusion.models import _SDXL_COMPONENTS

    fake = tmp_path / "base"
    fake.mkdir()
    (fake / "model_index.json").write_text("{}")
    expected = {}
    for relative in _SDXL_COMPONENTS:
        target = fake / relative
        target.parent.mkdir(parents=True, exist_ok=True)
        target.write_bytes(b"component " + relative.encode())
        expected[relative] = sha256(target.read_bytes()).hexdigest()

    hashes, fingerprint = _verify_components(fake, MODEL_PROFILES["sdxl-base"])

    assert hashes == expected                      # recorded, not pre-pinned
    assert len(fingerprint) == 64
    with pytest.raises(ValueError, match="SHA-256 mismatch for pinned turbo"):
        _verify_components(fake, MODEL_PROFILES["turbo"])


def test_download_uses_the_selected_profile(tmp_path, monkeypatch):
    import sys
    import types

    calls = []

    def snapshot_download(**kwargs):
        calls.append(kwargs)
        raise SystemExit("stop after recording")

    module = types.ModuleType("huggingface_hub")
    module.snapshot_download = snapshot_download
    monkeypatch.setitem(sys.modules, "huggingface_hub", module)

    base = MODEL_PROFILES["sdxl-base"]
    with pytest.raises(SystemExit):
        cli._download_model(tmp_path / "base", base)

    assert calls[0]["repo_id"] == "stabilityai/stable-diffusion-xl-base-1.0"
    assert calls[0]["revision"] == base.revision
