import sys

import numpy as np
import pytest
from PIL import Image

from forge.diffusion import CacheColdError, GenerationContext, GenerationMode, generate


def test_cached_mode_fails_on_a_cold_cache(tmp_path):
    ctx = GenerationContext("basalt", cache_root=tmp_path)

    with pytest.raises(CacheColdError, match="dark_rock"):
        generate(ctx, GenerationMode.cached)


def test_cached_mode_reads_anchor_without_initializing_gpu(tmp_path, monkeypatch):
    # A cached run has to work even when the GPU stack cannot be imported.
    monkeypatch.setitem(sys.modules, "torch", None)
    monkeypatch.setitem(sys.modules, "diffusers", None)
    rgb = np.full((32, 32, 3), [19, 77, 148], dtype=np.uint8)
    Image.fromarray(rgb).save(tmp_path / "dark_rock_master.png")
    ctx = GenerationContext("basalt", size=32, cache_root=tmp_path)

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
