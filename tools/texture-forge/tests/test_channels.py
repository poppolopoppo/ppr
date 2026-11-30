import numpy as np
import pytest
from PIL import Image

from forge.channels import PLANES, PlaneContext, render
from forge.channels.albedo import (BACKGROUND_MAX_CODE, BACKGROUND_MIN_CODE, background_rgba, lab_white,
                                   showcase_colour)
from forge.channels.normal import lab_flat_normal, showcase_normal
from forge.channels.emissive import emissive_data
from pathlib import Path

from forge.channels.normal import normal_rgb
from forge.channels.roughness import roughness_data
from forge.diffusion import GenerationContext, GenerationMode
from forge.diffusion.channels import _wrap_gauss_np, roughness_from_albedo
from forge.generation import TEX_SIZE, authored_surface_base, prepare_terrain
from forge.structure import AUTHORED_SURFACES, technique_of


def test_plane_set():
    assert PLANES == ("albedo", "normal", "ao", "roughness", "height", "emissive")


@pytest.fixture
def terrain():
    shade = np.linspace(0.65, 0.95, 16, dtype=np.float32)
    rgb = np.tile(shade[None, :, None] * [1.0, 0.75, 0.65], (16, 1, 1)).astype(np.float32)
    height = np.tile(shade, (16, 1))
    return PlaneContext(rgb, height, "water", "#FFE0C0", size=16)


@pytest.mark.parametrize(
    "name, shape",
    [
        ("albedo", (16, 16, 3)), ("normal", (16, 16, 3)),
        ("ao", (16, 16)), ("roughness", (16, 16)), ("height", (16, 16)),
        ("emissive", (16, 16, 3)),
    ],
)
def test_plane_dtype_and_shape(terrain, name, shape):
    plane = render(name, terrain)
    assert plane.dtype == np.uint8
    assert plane.shape == shape


def test_emissive_keeps_chroma(terrain):
    assert np.any(render("emissive", terrain)[..., 0] != render("emissive", terrain)[..., 1])


def test_every_background_prompt_names_geology():
    from forge.anchors import BACKGROUND_LAYERS, _background_prompt
    assert len(BACKGROUND_LAYERS) == 12
    for stem in BACKGROUND_LAYERS:
        text = _background_prompt(f"background_{stem}").lower()
        assert "abstract" not in text
        assert any(word in text for word in ("strata", "shelf", "outcrop", "rock face"))


def test_derived_stencil_is_two_level_and_keeps_coverage():
    from forge.channels.albedo import derive_background_stencil

    field = np.tile(np.linspace(0, 1, 256, endpoint=False), (256, 1))
    stencil = derive_background_stencil(field, coverage=0.25, level=204)

    assert stencil.shape == (256, 256)
    assert set(np.unique(stencil)) == {0, 204}
    assert np.count_nonzero(stencil) == round(0.25 * stencil.size)


def test_derived_stencil_hits_the_exact_count_with_ties():
    from forge.channels.albedo import derive_background_stencil

    field = np.zeros((100, 100))
    field[:50] = 1.0
    stencil = derive_background_stencil(field, coverage=0.25, level=255)

    assert np.count_nonzero(stencil) == 2500
    assert set(np.unique(stencil)) == {0, 255}


def test_derived_stencil_rejects_an_invalid_coverage():
    from forge.channels.albedo import derive_background_stencil

    with pytest.raises(ValueError, match="coverage"):
        derive_background_stencil(np.zeros((4, 4)), coverage=0.0, level=255)


def test_background_preserves_the_exact_stencil(tmp_path):
    alpha = np.tile((np.arange(1024) % 256).astype(np.uint8), (1024, 1))
    stencil = tmp_path / "background_alpha.png"
    Image.fromarray(alpha).save(stencil)
    # a shape field, not a colour: the finish keeps only its luminance
    ramp = np.linspace(0.15, 0.85, 1024, dtype=np.float32)[None, :, None]
    rgb = np.broadcast_to(ramp, (1024, 1024, 3)).copy()
    rgb[..., 1] *= 0.7
    rgb[..., 2] *= 0.4
    target = np.asarray((124, 130, 137, 144, 151, 158, 164), dtype=np.float64) / 255.0

    rgba = background_rgba(rgb, stencil, target, size=1024)

    np.testing.assert_array_equal(rgba[..., 3], alpha)
    # exactly grayscale: one value in all three channels, no channel ratios
    np.testing.assert_array_equal(rgba[..., 0], rgba[..., 1])
    np.testing.assert_array_equal(rgba[..., 1], rgba[..., 2])

    codes = np.percentile(rgba[..., 0].astype(np.float32),
                          [5, 10, 25, 50, 75, 90, 95])
    np.testing.assert_allclose(codes, target * 255.0, atol=1.0)
    # tails move toward the authored limits without leaving the output bound
    assert rgba[..., 0].min() >= BACKGROUND_MIN_CODE
    assert rgba[..., 0].max() <= BACKGROUND_MAX_CODE


def test_background_clamps_the_tails_to_the_authored_bound(tmp_path):
    """A shape field whose tails would leave 112..184 must be clamped, not allow it.

    A ramp spans its whole range, so the outer texels extrapolate below p5 and
    above p95. With a target that already spans the bound, those tails would
    leave it; they must stop at 112 and 184.
    """
    alpha = np.full((1024, 1024), 255, dtype=np.uint8)
    stencil = tmp_path / "background_alpha.png"
    Image.fromarray(alpha).save(stencil)
    ramp = np.linspace(0.0, 1.0, 1024, dtype=np.float32)[None, :, None]
    rgb = np.broadcast_to(ramp, (1024, 1024, 3)).copy()
    target = np.asarray(
        (BACKGROUND_MIN_CODE, 124, 136, 148, 160, 172, BACKGROUND_MAX_CODE), dtype=np.float64) / 255.0

    rgba = background_rgba(rgb, stencil, target, size=1024)

    values = rgba[..., 0].astype(np.int32)
    assert values.min() == BACKGROUND_MIN_CODE
    assert values.max() == BACKGROUND_MAX_CODE
    np.testing.assert_array_equal(rgba[..., 0], rgba[..., 1])
    np.testing.assert_array_equal(rgba[..., 1], rgba[..., 2])


def test_background_rejects_a_nearly_constant_draw(tmp_path):
    alpha = np.full((1024, 1024), 255, dtype=np.uint8)
    stencil = tmp_path / "background_alpha.png"
    Image.fromarray(alpha).save(stencil)
    flat = np.full((1024, 1024, 3), 0.5, dtype=np.float32)
    flat += np.random.default_rng(0).normal(0, 1e-4, flat.shape).astype(np.float32)

    with pytest.raises(ValueError, match="nearly constant"):
        background_rgba(flat, stencil, (0.35, 0.4, 0.45, 0.5, 0.55, 0.6, 0.65), size=1024)


def test_background_rejects_a_mismatched_size(tmp_path):
    stencil = tmp_path / "alpha.png"
    Image.fromarray(np.full((1024, 1024), 255, np.uint8), "L").save(stencil)
    with pytest.raises(ValueError, match="expected 1024"):
        background_rgba(np.zeros((512, 512, 3), np.uint8), stencil,
                        (0.4,) * 7, size=1024)


def test_procedural_background_sends_normalized_raw(tmp_path):
    from types import SimpleNamespace

    from forge.anchors import BACKGROUND_SIZE
    from forge.diffusion import GenerationMode
    from forge.run import _special_texture

    name = "background_frontier_distant"
    structure = tmp_path / "structure"
    (structure / "backgrounds").mkdir(parents=True)
    Image.fromarray(np.full((512, 512), 255, np.uint8), "L").save(
        structure / "backgrounds" / f"{name}_alpha.png")
    binding = SimpleNamespace(source_basename=f"{name}.png", role="colour")
    calibration = {"background_luminance": {name: (0.35, 0.4, 0.45, 0.5, 0.55, 0.6, 0.65)}}
    captured = {}

    def sink(stem, pixels):
        captured["pixels"] = pixels

    result = _special_texture(binding, structure, GenerationMode.procedural, 11, calibration, None,
                              raw_sink=sink)

    assert result.shape == (BACKGROUND_SIZE, BACKGROUND_SIZE, 4)
    assert captured["pixels"].max() <= 1.0
    assert 0.0 < captured["pixels"].mean() < 0.95


def test_background_rejects_a_non_square_stencil(tmp_path):
    alpha = np.full((512, 511), 255, np.uint8)
    stencil = tmp_path / "background_alpha.png"
    Image.fromarray(alpha).save(stencil)
    ramp = np.tile(np.linspace(0.1, 0.9, 1024, dtype=np.float32)[None, :, None], (1024, 1, 3))

    with pytest.raises(ValueError, match="square"):
        background_rgba(ramp, stencil, (0.35, 0.4, 0.45, 0.5, 0.55, 0.6, 0.65), size=1024)


def test_background_stencil_wraps_across_both_axes(tmp_path):
    alpha = np.zeros((512, 512), np.uint8)
    alpha[:8, :8] = 255
    stencil = tmp_path / "background_alpha.png"
    Image.fromarray(alpha).save(stencil)
    ramp = np.tile(np.linspace(0.1, 0.9, 1024, dtype=np.float32)[None, :, None], (1024, 1, 3))

    rgba = background_rgba(ramp, stencil, (0.35, 0.4, 0.45, 0.5, 0.55, 0.6, 0.65), size=1024)

    assert rgba[0, 0, 3] > 0 and rgba[-1, -1, 3] > 0


def test_background_resizes_the_stencil_torus_safely(tmp_path):
    from forge.channels.albedo import _wrap_resize

    alpha = np.tile((np.arange(512) % 256).astype(np.uint8), (512, 1))
    stencil = tmp_path / "background_alpha.png"
    Image.fromarray(alpha).save(stencil)
    ramp = np.tile(np.linspace(0.1, 0.9, 1024, dtype=np.float32)[None, :, None], (1024, 1, 3))

    rgba = background_rgba(ramp, stencil, (0.35, 0.4, 0.45, 0.5, 0.55, 0.6, 0.65), size=1024)

    np.testing.assert_array_equal(
        rgba[..., 3], _wrap_resize(alpha, 1024, Image.Resampling.BICUBIC))


def test_background_feather_is_opt_in(tmp_path):
    alpha = np.full((1024, 1024), 255, dtype=np.uint8)
    stencil = tmp_path / "background_alpha.png"
    Image.fromarray(alpha).save(stencil)
    ramp = np.tile(np.linspace(0.1, 0.9, 1024, dtype=np.float32)[None, :, None],
                   (1024, 1, 3))
    target = (0.35, 0.4, 0.45, 0.5, 0.55, 0.6, 0.65)

    plain = background_rgba(ramp, stencil, target, size=1024)
    feathered = background_rgba(ramp, stencil, target, size=1024, feather=True)

    assert not np.array_equal(plain[..., 0], feathered[..., 0])
    # The feather is a border band; the interior may still move by one code
    # because the seven-percentile mapping is global and re-anchors when the
    # border changes.
    interior = np.s_[40:-40, 40:-40, 0]
    assert np.abs(plain[interior].astype(np.int16) -
                  feathered[interior].astype(np.int16)).max() <= 1


def test_background_replays_only_its_recorded_seed(tmp_path):
    from types import SimpleNamespace

    from forge.anchors import background_rgb
    from forge.diffusion import CacheColdError, GenerationMode
    from forge.diffusion.replay import RunSampler
    from forge.run import _special_texture

    class Sampler:
        def txt2img(self, prompts, size, seeds, steps, guidance, negative):
            assert prompts[0].startswith(
                "Seamless repeating grayscale game backdrop, pale neutral values")
            assert "stone" not in prompts[0].lower()
            assert "amber" in negative      # the light owns the colour words
            assert size == 1024
            phase = (seeds[0] % 997) / 997.0
            ramp = 0.1 + 0.8 * ((np.linspace(0, 1, size, dtype=np.float32)
                                 + phase) % 1.0)
            return np.broadcast_to(ramp[None, :, None],
                                   (1, size, size, 3)).copy()

    name = "background_frontier_caverns"
    one = background_rgb(Sampler(), name, seed=11, steps=4, guidance=1.0)
    two = background_rgb(Sampler(), name, seed=12, steps=4, guidance=1.0)

    assert one.shape == (1024, 1024, 3)
    assert not np.array_equal(one, two)

    structure = tmp_path / "structure"
    (structure / "backgrounds").mkdir(parents=True)
    alpha = np.tile((np.arange(1024) % 256).astype(np.uint8), (1024, 1))
    Image.fromarray(alpha).save(structure / "backgrounds" / f"{name}_alpha.png")
    binding = SimpleNamespace(source_basename=f"{name}.png", role="colour")
    calibration = {"background_luminance": {name: (0.35, 0.4, 0.45, 0.5, 0.55, 0.6, 0.65)}}

    model = {"name": "turbo"}
    live = RunSampler(Sampler(), seed=11, recipe="background", model=model, environment={"python": "producer"},
                      directory=tmp_path)
    expected = _special_texture(binding, structure, GenerationMode.diffusion, 11, calibration, live)
    replay = RunSampler.replay(tmp_path, seed=11, recipe="background", profile=model)
    np.testing.assert_array_equal(
        _special_texture(binding, structure, GenerationMode.cached, 11, calibration, replay), expected)
    with pytest.raises(CacheColdError, match="missing preview"):
        _special_texture(binding, structure, GenerationMode.cached, 12, calibration, replay)


def test_showcase_colour_is_relit_and_normal_pixels_are_unchanged(tmp_path):
    source = tmp_path / "showcase.png"
    Image.fromarray(np.array([[[64, 96, 128, 211], [128, 128, 255, 255]]], dtype=np.uint8)).save(source)

    np.testing.assert_array_equal(showcase_normal(source), np.asarray(Image.open(source)))
    colour = showcase_colour(source)
    assert colour[0, 0, 0] > 64
    assert colour[0, 1, 2] == 255
    np.testing.assert_array_equal(colour[..., 3], [[211, 255]])


def test_missing_showcase_structure_does_not_fall_back(tmp_path):
    with pytest.raises(FileNotFoundError, match="missing.png"):
        showcase_colour(tmp_path / "missing.png")


def test_lighting_lab_constants():
    np.testing.assert_array_equal(lab_white(), np.full((4, 4, 3), 255, dtype=np.uint8))
    np.testing.assert_array_equal(lab_flat_normal(), np.broadcast_to([128, 128, 255], (4, 4, 3)))


def test_tile_size() -> None:
    assert TEX_SIZE == 256


def test_roughness_profiles() -> None:
    rng = np.random.default_rng(4)
    alb = np.clip(_wrap_gauss_np(rng.random((64, 64, 3)).astype(np.float32),
                                 1.0) * 2.0, 0, 1)
    gem = roughness_from_albedo(alb, 0.08, name="ruby")
    metal = roughness_from_albedo(alb, 0.40, name="iron")
    rock = roughness_from_albedo(alb, 0.78, name="basalt")
    assert gem.mean() < 0.20 and gem.std() < 0.02
    assert metal.mean() < rock.mean()
    assert gem.std() < metal.std() < rock.std()
    assert rock.mean() > 0.70


def test_muck_wet_sheen() -> None:
    rng = np.random.default_rng(9)
    alb = _wrap_gauss_np(rng.random((64, 64, 3)).astype(np.float32), 1.0)
    h = _wrap_gauss_np(rng.random((64, 64)).astype(np.float32), 4.0)
    dry = roughness_from_albedo(alb, 0.60, name="algae")
    wet = roughness_from_albedo(alb, 0.60, name="algae", h=h)
    assert wet.mean() < dry.mean()


def test_matte_terrain():
    rng = np.random.default_rng(9)
    a = rng.random((64, 64, 3)).astype(np.float32)
    for name in ['basalt', 'granite', 'sandstone', 'masonry', 'dirt', 'sand']:
        rough = roughness_from_albedo(a, 0.7, name=name)
        assert rough.min() >= 0.84, (name, rough.min())
        assert rough.mean() > 0.89, (name, rough.mean())
    gem = roughness_from_albedo(a, 0.08, name='ruby')
    metal = roughness_from_albedo(a, 0.3, name='copper')
    assert gem.mean() < 0.15 and metal.mean() < 0.4


def test_gas_does_not_receive_rock_wear():
    from forge.wear import wear_layers

    gas = np.random.default_rng(11).random((32, 32, 3), dtype=np.float32)
    np.testing.assert_array_equal(wear_layers(gas, "chlorine"), gas)


def test_pinned_reject_keeps_analytic_height_without_inverting(monkeypatch):
    def unexpected_inversion(*args, **kwargs):
        pytest.fail("a pinned reject has no production inversion")

    monkeypatch.setattr("forge.generation.adopt_height", unexpected_inversion)
    ctx = GenerationContext("granite", size=64)
    terrain = prepare_terrain(ctx, GenerationMode.procedural, target_hex="#888888",
                              roughness=0.8, normal_depth=0.25, size=32)
    assert terrain.normal_depth == 0.25
    assert np.ptp(terrain.height) > 0


def test_ore_regions():
    a = np.full((64, 64, 3), 0.35, np.float32)
    a[16:48, 20:44] = [0.1, 0.5, 0.12]
    mask = np.zeros((64, 64), np.float32)
    mask[16:48, 20:44] = 1
    rough = roughness_data(a, 0.5, name='copper_ore', mineral_mask=mask)
    glow = emissive_data(a, 'copper_ore', '#C07F47', mineral_mask=mask)
    assert rough[mask == 0].min() > 0.85
    assert rough[mask == 1].max() < 0.35
    assert glow[mask == 0].max() == 0
    assert glow[mask == 1].mean() > 0.08


def test_ao_darkens_valleys_not_peaks():
    """Occlusion lives in crevices. The old cavity band subtracted
    raisedness, which darkened PEAKS. A high-frequency ripple whose sigma-9
    blur is flat isolates the cavity term from the broad AO term: only the
    crevice band varies, so the valley must be the darker one."""
    from forge.diffusion.channels import ao_from_height
    S = 128
    x = np.arange(S, dtype=np.float32)
    h = np.tile(np.sin(2 * np.pi * x / 16.0), (S, 1))
    ao = ao_from_height(h)
    peak = ao[:, 4].mean()      # sin = +1
    valley = ao[:, 12].mean()   # sin = -1
    assert valley < peak - 0.01, ("AO darkens peaks, not valleys",
                                  float(peak), float(valley))


def test_normal_strength_scales_with_resolution():
    """One shipped convention: 4.0 per 128 px, so 8.0 at 256.

    The old code measured the adoption clamp at 4.0 but encoded at 8.0,
    shipping copper at mean |n.xy| 0.468 against a 0.180 reference.
    """
    from forge.diffusion.channels import normal_strength
    assert abs(normal_strength(128) - 4.0) < 1e-9
    assert abs(normal_strength(256) - 8.0) < 1e-9


def test_normal_magnitude_uses_the_ship_convention():
    """`normal_magnitude` is the adoption gate's measure; it must describe
    the same surface the encoder ships."""
    from forge.diffusion.channels import normal_from_height, normal_strength
    from forge.diffusion.shading_inversion import normal_magnitude
    rng = np.random.default_rng(11)
    h = np.cumsum(rng.normal(0, 1, (256, 256)), axis=0)
    h = (h - h.mean()).astype(np.float32)
    want = float(np.hypot(*normal_from_height(
        h, normal_strength(256))[..., :2].transpose(2, 0, 1)).mean())
    got = normal_magnitude(h)
    assert abs(got - want) < 1e-4, (got, want)


def test_encoded_normal_uses_the_ship_convention():
    """The encoder must not apply its own strength on top of the calibrated
    height (the old `4.0 * size / 128` duplicated the convention)."""
    from forge.diffusion.channels import normal_from_height, normal_strength
    rng = np.random.default_rng(12)
    h = np.cumsum(rng.normal(0, 1, (256, 256)), axis=1).astype(np.float32)
    h = h - h.mean()
    enc = normal_rgb(np.zeros((256, 256, 3), np.float32), 256,
                        height=h)
    dec = enc.astype(np.float32) / 255.0 * 2.0 - 1.0
    got = float(np.hypot(dec[..., 0], dec[..., 1]).mean())
    want = float(np.hypot(*normal_from_height(
        h, normal_strength(256))[..., :2].transpose(2, 0, 1)).mean())
    assert abs(got - want) < 1e-2, (got, want)


@pytest.mark.parametrize("name", sorted(AUTHORED_SURFACES))
def test_authored_sources(name, tmp_path):
    repo = Path(__file__).resolve().parents[3]
    base = authored_surface_base(repo, tmp_path, name, 512)

    assert technique_of(name) == "authored"
    assert base.shape == (512, 512, 3)
    assert np.ptp(base) > 0


def test_authored_exports(tmp_path):
    repo = Path(__file__).resolve().parents[3]

    def terrain_for(name, tint):
        base = authored_surface_base(repo, tmp_path, name, 512)
        return prepare_terrain(GenerationContext(name), GenerationMode.procedural, target_hex=tint,
                               roughness=0.8, normal_depth=0.235, authored_base=base)

    masonry = terrain_for("masonry", "#ABABAB")
    albedo = render("albedo", masonry).astype(float).mean(-1)
    height = render("height", masonry).astype(float)
    mortar = np.s_[16:48, 62:66]
    face = np.s_[16:48, 24:40]
    assert albedo[face].mean() > albedo[mortar].mean() + 5
    assert height[face].mean() > height[mortar].mean() + 10

    copper = render("albedo", terrain_for("copper", "#CA7948"))
    assert copper[..., 0].mean() > 1.6 * copper[..., 2].mean()
