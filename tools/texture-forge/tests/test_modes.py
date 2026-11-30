import sys

import numpy as np
import pytest

from forge.diffusion import CacheColdError, GenerationContext, GenerationMode, generate
from forge.diffusion.augment import _augment_score
from forge.diffusion.augment import diffuse_augmentation
from forge.diffusion.replay import RunSampler
from forge.generation import _augment


def test_cached_mode_fails_without_a_preview_sampler():
    ctx = GenerationContext("basalt")

    with pytest.raises(CacheColdError, match="dark_rock"):
        generate(ctx, GenerationMode.cached)


def test_cached_mode_reads_anchor_without_initializing_gpu(tmp_path, monkeypatch):
    # A cached run has to work even when the GPU stack cannot be imported.
    monkeypatch.setitem(sys.modules, "torch", None)
    monkeypatch.setitem(sys.modules, "diffusers", None)
    class Backend:
        def img2img(self, prompts, init, size, seeds, steps, guidance, strength, negative):
            return np.full((1, size, size, 3), 0.75, dtype=np.float32)

    model = {"name": "turbo"}
    reference = {"materials": {"dark_rock": {"luminance_p": [15, 30, 50]}}}
    live = RunSampler(Backend(), seed=11, recipe="recipe", model=model, environment={"python": "producer"},
                      directory=tmp_path)
    expected = generate(GenerationContext("basalt", size=32, sampler=live, reference=reference),
                        GenerationMode.diffusion)

    replay = RunSampler.replay(tmp_path, seed=11, recipe="recipe", profile=model)
    ctx = GenerationContext("basalt", size=32, sampler=replay, reference=reference)
    np.testing.assert_array_equal(generate(ctx, GenerationMode.cached), expected)


def test_preview_record_cannot_replay_a_different_run_seed(tmp_path):
    class Backend:
        def txt2img(self, prompts, size, seeds, steps, guidance, negative):
            return np.full((1, size, size, 3), 112 / 255, np.float32)

    model = {"name": "turbo"}
    record = RunSampler(Backend(), seed=11, recipe="recipe-A", model=model, environment={"python": "producer"},
                        directory=tmp_path)
    expected = record.txt2img(["fixture"], 4, [22], 4, 1.0, "")
    replay = RunSampler.replay(tmp_path, seed=11, recipe="recipe-A", profile=model)
    np.testing.assert_array_equal(replay.txt2img(["fixture"], 4, [22], 4, 1.0, ""), expected)

    with pytest.raises(CacheColdError, match="seed"):
        RunSampler.replay(tmp_path, seed=12, recipe="recipe-A", profile=model)
    with pytest.raises(CacheColdError, match="recipe"):
        RunSampler.replay(tmp_path, seed=11, recipe="recipe-B", profile=model)
    with pytest.raises(CacheColdError, match="checkpoint"):
        RunSampler.replay(tmp_path, seed=11, recipe="recipe-A", profile={"name": "other"})
    with pytest.raises(CacheColdError, match="missing preview"):
        replay.txt2img(["different prompt"], 4, [22], 4, 1.0, "")
    next(tmp_path.glob("*.npy")).write_bytes(b"changed sample")
    with pytest.raises(CacheColdError, match="stale preview"):
        replay.txt2img(["fixture"], 4, [22], 4, 1.0, "")


def test_procedural_mode_renders_without_a_sampler():
    ctx = GenerationContext("basalt", size=64, seed=11)

    tile = generate(ctx, GenerationMode.procedural)

    assert tile.shape == (64, 64, 3)
    assert tile.dtype == np.float32
    assert np.ptp(tile) > 0
    np.testing.assert_array_equal(tile, generate(ctx, GenerationMode.procedural))


def test_diffusion_builds_fresh_anchors_and_shares_only_this_runs_family():
    class Sampler:
        seeds = []

        def img2img(self, prompts, init, size, seeds, steps, guidance, strength, negative):
            self.seeds.extend(seeds)
            return np.full((1, size, size, 3), 0.75, dtype=np.float32)

    reference = {"materials": {"dark_rock": {"luminance_p": [15, 30, 50]}}}
    sampler = Sampler()
    first = GenerationContext("basalt", size=32, sampler=sampler, reference=reference)
    second = GenerationContext("granite", size=32, sampler=sampler, reference=reference, anchors=first.anchors)
    third = GenerationContext("gneiss", size=32, sampler=sampler, reference=reference, anchors=first.anchors)

    assert np.all(generate(first, GenerationMode.diffusion) == 0.75)
    assert np.all(generate(second, GenerationMode.diffusion) == 0.75)
    assert np.all(generate(third, GenerationMode.diffusion) == 0.75)
    assert sampler.seeds == [83335819, 1269309647]


def test_diffusion_refuses_unpinned_weights_before_backend_initialization(tmp_path, monkeypatch):
    from forge.diffusion.models import load_model

    monkeypatch.setitem(sys.modules, "torch", None)
    (tmp_path / "model_index.json").write_text("{}", encoding="utf-8")
    weights = tmp_path / "text_encoder/model.fp16.safetensors"
    weights.parent.mkdir()
    weights.write_bytes(b"weights from another checkpoint")

    with pytest.raises(ValueError, match="SHA-256 mismatch"):
        load_model(model_dir=tmp_path)


def test_augment_score_penalises_grain_and_hue_drift():
    """More high-frequency energy is not automatically better texture."""
    rng = np.random.default_rng(5)
    alb = np.clip(0.4 + rng.normal(0, 0.02, (64, 64, 3)), 0, 1).astype(np.float32)
    fine = rng.normal(0, 0.06, (64, 64, 1)).astype(np.float32)
    grain = np.clip(alb + fine, 0, 1)
    clean = np.clip(alb + fine * 0.15, 0, 1)
    s_grain = _augment_score(grain, alb)
    s_clean = _augment_score(clean, alb)
    assert s_clean > 0.5, float(s_clean)
    assert s_grain < s_clean, (float(s_grain), float(s_clean))
    # a hue-rotated candidate of the same detail must lose to the aligned one
    shifted = np.stack([clean[..., 1], clean[..., 2], clean[..., 0]], -1)
    assert _augment_score(shifted, alb) < _augment_score(clean, alb)


def test_augmentation_replay_requires_the_same_input_tile(tmp_path):
    name, tint = "copper_ore", "#A9713C"
    rgb = np.full((64, 64, 3), 0.45, dtype=np.float32)

    class Backend:
        def img2img(self, prompts, init, size, seeds, steps, guidance, strength, negative):
            return init[None]

    model = {"name": "turbo"}
    live = RunSampler(Backend(), seed=11, recipe="recipe", model=model, environment={"python": "producer"},
                      directory=tmp_path)
    expected = _augment(GenerationContext(name, sampler=live), GenerationMode.diffusion, rgb, tint)
    replay = RunSampler.replay(tmp_path, seed=11, recipe="recipe", profile=model)
    ctx = GenerationContext(name, sampler=replay)

    np.testing.assert_array_equal(_augment(ctx, GenerationMode.cached, rgb, tint), expected)
    with pytest.raises(CacheColdError, match="missing preview"):
        _augment(ctx, GenerationMode.cached, rgb + 0.1, tint)


@pytest.mark.parametrize("name,tint,colour,feature", [
    ("basalt", "#823CBE", "violet", "angular fracture facets"),
    ("chlorine", "#285A32", "forest green", "wispy volumetric billows"),
    ("fluorite", "#000000", "violet", "crystal cleavage planes"),
])
def test_augmentation_prompt_keeps_colour_words_and_distinguishing_feature(name, tint, colour, feature):
    class Backend:
        def img2img(self, prompts, init, size, seeds, steps, guidance, strength, negative):
            self.prompt, = prompts
            return init[None]

    backend = Backend()
    tile = np.full((4, 4, 3), 0.45, np.float32)
    diffuse_augmentation(backend, tile, name, tint, seed=11, candidates=1,
                         steps=4, guidance=1.0, strength=0.38)

    assert f"{colour} palette" in backend.prompt
    assert feature in backend.prompt
    assert backend.prompt.index(feature) < backend.prompt.index("game texture")


def test_augmentation_propagates_sampling_failure():
    class BrokenSampler:
        def img2img(self, *args):
            raise RuntimeError("GPU augmentation reached")

    with pytest.raises(RuntimeError, match="GPU augmentation reached"):
        diffuse_augmentation(BrokenSampler(), np.full((4, 4, 3), 0.45, np.float32), "copper_ore", "#A9713C", seed=11,
                             steps=4, guidance=1.0, strength=0.38)


def test_augmentation_returns_the_processed_sample():
    class Backend:
        def img2img(self, prompts, init, size, seeds, steps, guidance, strength, negative):
            return np.full((1, size, size, 3), 0.75, np.float32)

    tile = np.full((4, 4, 3), 0.25, np.float32)
    outcome = diffuse_augmentation(Backend(), tile, "basalt", "#808080", seed=11, candidates=1,
                                   steps=4, guidance=1.0, strength=0.38)
    np.testing.assert_allclose(outcome, tile, atol=2 / 255)
