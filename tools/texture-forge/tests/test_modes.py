import hashlib
import sys

import numpy as np
import pytest
from PIL import Image

from forge.diffusion import CacheColdError, GenerationContext, GenerationMode, generate
from forge.diffusion.augment import _augment_score
from forge.diffusion.augment import augmentation_cache_path, diffuse_augmentation
from forge.diffusion.modes import anchor_cache_paths
from forge.generation import _augment


def test_cached_mode_fails_on_a_cold_cache(tmp_path):
    ctx = GenerationContext("basalt", cache_root=tmp_path)

    with pytest.raises(CacheColdError, match="dark_rock"):
        generate(ctx, GenerationMode.cached)


def test_cached_mode_reads_anchor_without_initializing_gpu(tmp_path, monkeypatch):
    # A cached run has to work even when the GPU stack cannot be imported.
    monkeypatch.setitem(sys.modules, "torch", None)
    monkeypatch.setitem(sys.modules, "diffusers", None)
    rgb = np.full((32, 32, 3), [19, 77, 148], dtype=np.uint8)
    stale = tmp_path / "dark_rock_master.png"
    Image.fromarray(np.full_like(rgb, 9)).save(stale)
    ctx = GenerationContext("basalt", size=32, cache_root=tmp_path)

    with pytest.raises(CacheColdError, match="dark_rock"):
        generate(ctx, GenerationMode.cached)

    master, _ = anchor_cache_paths(tmp_path, "dark_rock", 0)
    assert master != stale
    Image.fromarray(rgb).save(master)
    np.testing.assert_array_equal(generate(ctx, GenerationMode.cached), rgb.astype(np.float32) / 255)


def test_procedural_mode_renders_even_with_a_cache_entry(tmp_path):
    Image.fromarray(np.zeros((64, 64, 3), dtype=np.uint8)).save(tmp_path / "dark_rock_master.png")
    ctx = GenerationContext("basalt", size=64, seed=11, cache_root=tmp_path)

    tile = generate(ctx, GenerationMode.procedural)

    assert tile.shape == (64, 64, 3)
    assert tile.dtype == np.float32
    assert np.ptp(tile) > 0
    np.testing.assert_array_equal(tile, generate(ctx, GenerationMode.procedural))


def test_diffusion_builds_fresh_anchors_and_shares_only_this_runs_family(tmp_path):
    class Sampler:
        seeds = []

        def img2img(self, prompts, init, size, seeds, steps, guidance, strength, negative):
            self.seeds.extend(seeds)
            return np.full((1, size, size, 3), 0.75, dtype=np.float32)

    Image.fromarray(np.zeros((32, 32, 3), dtype=np.uint8)).save(tmp_path / "dark_rock_master.png")
    reference = {"materials": {"dark_rock": {"luminance_p": [15, 30, 50]}}}
    sampler = Sampler()
    first = GenerationContext("basalt", size=32, sampler=sampler, reference=reference, cache_root=tmp_path)
    second = GenerationContext("granite", size=32, sampler=sampler, reference=reference, anchors=first.anchors)

    assert np.all(generate(first, GenerationMode.diffusion) == 0.75)
    assert np.all(generate(second, GenerationMode.diffusion) == 0.75)
    assert len(set(sampler.seeds)) == 5
    assert len(sampler.seeds) == 5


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


def test_augment_cache_key_tracks_host_revision(tmp_path, monkeypatch):
    from forge.diffusion import augment, revision

    name, tint = "copper_ore", "#A9713C"
    ctx = GenerationContext(name, cache_root=tmp_path)
    rgb = np.full((64, 64, 3), 0.45, dtype=np.float32)
    expected = augmentation_cache_path(tmp_path, name, tint)
    old_key = hashlib.md5(f"{name}|{tint}|v3c2|12".encode()).hexdigest()[:16]
    stale = tmp_path / f"aug__{name}__{old_key}.png"
    assert expected != stale
    Image.fromarray((rgb * 255).astype(np.uint8)).save(stale)
    with pytest.raises(CacheColdError, match="missing augmentation"):
        _augment(ctx, GenerationMode.cached, rgb, tint)

    Image.fromarray((rgb * 255).astype(np.uint8)).save(expected)
    assert _augment(ctx, GenerationMode.cached, rgb, tint).shape == rgb.shape

    original_model = revision.MODEL_REVISION
    monkeypatch.setattr(revision, "MODEL_REVISION", original_model + "-other")
    assert augmentation_cache_path(tmp_path, name, tint) != expected
    with pytest.raises(CacheColdError, match="missing augmentation"):
        _augment(ctx, GenerationMode.cached, rgb, tint)
    monkeypatch.setattr(revision, "MODEL_REVISION", original_model)

    monkeypatch.setattr(augment, "HOST_REVISION", "")
    assert augmentation_cache_path(tmp_path, name, tint) != expected
    with pytest.raises(CacheColdError, match="missing augmentation"):
        _augment(ctx, GenerationMode.cached, rgb, tint)

    class BrokenSampler:
        def img2img(self, *args):
            raise RuntimeError("GPU augmentation reached")

    with pytest.raises(RuntimeError, match="GPU augmentation reached"):
        diffuse_augmentation(BrokenSampler(), rgb, name, tint, seed=11,
                             steps=4, guidance=1.0, strength=0.38)
