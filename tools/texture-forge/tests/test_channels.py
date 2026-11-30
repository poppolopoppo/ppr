import numpy as np
import pytest
from PIL import Image

from forge.channels import PLANES, PlaneContext, render
from forge.channels.albedo import background_rgba, lab_white, showcase_colour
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


def test_background_preserves_the_exact_stencil(tmp_path):
    alpha = np.tile(np.arange(512, dtype=np.uint8), (512, 1))
    stencil = tmp_path / "background_alpha.png"
    Image.fromarray(alpha).save(stencil)
    rgb = np.broadcast_to(np.array([0.62, 0.4, 0.22], dtype=np.float32), (512, 512, 3))

    rgba = background_rgba(rgb, stencil, (0.35, 0.4, 0.45, 0.5, 0.55, 0.6, 0.65))

    np.testing.assert_array_equal(rgba[..., 3], alpha)
    assert rgba[200, 200, 0] > rgba[200, 200, 2]


def test_background_requests_fresh_seeded_rgb_and_versions_its_cache(tmp_path):
    from types import SimpleNamespace

    from forge.anchors import background_rgb
    from forge.diffusion import CacheColdError, GenerationMode
    from forge.run import _special_texture, background_cache_path

    class Sampler:
        def txt2img(self, prompts, size, seeds, steps, guidance, negative):
            assert "amber" in prompts[0]
            assert size == 512
            return np.full((1, size, size, 3), seeds[0] % 256, dtype=np.float32) / 255

    name = "background_frontier_caverns"
    one = background_rgb(Sampler(), name, seed=11)
    two = background_rgb(Sampler(), name, seed=12)

    assert one.shape == (512, 512, 3)
    assert not np.array_equal(one, two)

    stale = tmp_path / f"bg__{name}.png"
    Image.fromarray(np.zeros((512, 512, 3), dtype=np.uint8)).save(stale)
    structure = tmp_path / "structure"
    (structure / "backgrounds").mkdir(parents=True)
    alpha = np.tile(np.arange(512, dtype=np.uint8), (512, 1))
    Image.fromarray(alpha).save(structure / "backgrounds" / f"{name}_alpha.png")
    binding = SimpleNamespace(source_basename=f"{name}.png", role="colour")
    calibration = {"background_luminance": {name: (0.35, 0.4, 0.45, 0.5, 0.55, 0.6, 0.65)}}

    with pytest.raises(CacheColdError, match="missing background anchor"):
        _special_texture(binding, structure, GenerationMode.cached, 11, calibration, None, tmp_path)

    cached = background_cache_path(tmp_path, name)
    assert cached != stale
    gradient = np.tile(np.linspace(0, 255, 512, dtype=np.uint8)[None, :, None], (512, 1, 3))
    Image.fromarray(gradient).save(cached)
    assert _special_texture(
        binding, structure, GenerationMode.cached, 11, calibration, None, tmp_path,
    ).shape == (512, 512, 4)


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
