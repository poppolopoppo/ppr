import numpy as np
import pytest
from PIL import Image

from forge.channels import PLANES, PlaneContext, render
from forge.channels.albedo import background_rgba, lab_white, showcase_colour
from forge.channels.normal import lab_flat_normal, showcase_normal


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


def test_background_requests_fresh_seeded_rgb():
    from forge.anchors import background_rgb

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
