"""Periodicity oracles for the fields that build a tile.

Every shipped texture is sampled with wrap addressing, so each generated field
must be a continuous function on the torus. These oracles check continuity and
one-sided smoothness *across the wrap cut* rather than comparing the first and
last texel: adjacent texels across the cut are a normal pixel apart, and a
periodic sawtooth with a step also satisfies "the field repeats".

The cut oracle is deliberately validated against negative controls (a
sawtooth and a kink) so a green suite means the oracle can fail.
"""

import copy
from dataclasses import replace

import numpy as np
import pytest

from forge.channels.albedo import _wrap_resize
from forge.structure import (
    _integer_wavevector,
    _integer_cycles,
    _striation,
    _toroidal_site_distance,
    _voronoi_fields,
    _voronoi_sites,
    _warp_axis,
    h32,
    vary_structure,
)
from pprlib.core import (
    MATERIAL_SPECS,
    _bed_albedo,
    sky_illumination,
)


EPSILONS = (1e-2, 1e-3, 1e-4)


# ------------------------------------------------------------------
# cut oracle
# ------------------------------------------------------------------
def _toroidal_difference(size: int):
    """Shortest toroidal difference, for fields whose values are positions."""
    def difference(a, b):
        return (a - b + size / 2.0) % size - size / 2.0
    return difference


def assert_smooth_across_cut(sample, *, amplitude, eps=EPSILONS,
                             difference=None, slope_rtol=1e-2):
    """Assert `sample` is a continuous, C1 function across the wrap cut.

    `sample(epsilon, side)` returns the field `epsilon` away from the cut on
    that side (+1 above, -1 below); `sample(0.0, 0)` is the cut itself. The
    value gap must vanish as epsilon shrinks, and the one-sided slopes taken
    at the smallest epsilon must agree. A field with a step fails the first
    test; a kink (continuous but not differentiable) fails the second.
    """
    subtract = difference or (lambda a, b: a - b)

    gaps = [float(np.max(np.abs(subtract(sample(e, 1), sample(e, -1)))))
            for e in eps]
    assert gaps[-1] <= 1e-3 * amplitude, gaps
    assert gaps[-1] < 0.5 * gaps[0], gaps

    e = eps[-1]
    centre = sample(0.0, 0)
    right = subtract(sample(e, 1), centre) / e
    left = subtract(centre, sample(e, -1)) / e
    scale = max(float(np.max(np.abs(right))), float(np.max(np.abs(left))), 1e-12)
    mismatch = float(np.max(np.abs(right - left)))
    assert mismatch <= slope_rtol * scale, (mismatch, scale)


def test_cut_oracle_rejects_a_sawtooth():
    """A periodic sawtooth has a step at the cut: the oracle must fail."""
    size = 64

    def sawtooth(eps, side):
        u = eps if side > 0 else size - eps
        return np.full((1, size), (u % size) / size)

    with pytest.raises(AssertionError):
        assert_smooth_across_cut(sawtooth, amplitude=1.0)


def test_cut_oracle_rejects_a_kink():
    """A triangle wave is continuous but kinked at the cut: slopes differ."""
    size = 64

    def triangle(eps, side):
        u = eps if side > 0 else size - eps
        phase = (u % size) / size
        return np.full((1, size), 1.0 - abs(2.0 * phase - 1.0))

    with pytest.raises(AssertionError):
        assert_smooth_across_cut(triangle, amplitude=1.0)


# ------------------------------------------------------------------
# domain warp
# ------------------------------------------------------------------
def _warp_samples(size, component, axis, *, amplitude, cycles, phase,
                  cosine=False):
    """One warp map sampled either side of the cut on `axis`.

    With the cut in y (axis 0) the x line varies along the cross-section and
    the y coordinate is the epsilon; with the cut in x the roles swap. The
    base is the axis being displaced and the driver is the other one.
    """
    line = np.arange(size, dtype=np.float64)
    other = line[None, :] if axis == 0 else line[:, None]

    def sample(eps, side):
        u = eps if side > 0 else size - eps
        base_is_u = (component == "x") == (axis == 1)
        base, driver = (u, other) if base_is_u else (other, u)
        return _warp_axis(base, driver, size, amplitude, cycles, phase,
                          cosine=cosine)

    return sample


def test_domain_warp_maps_are_smooth_across_both_cuts():
    """x bends as a function of y (and y as a function of x), whole cycles."""
    size = 96
    for cycles in (_integer_cycles(1.2), _integer_cycles(2.8)):
        for cosine in (False, True):
            for component in ("x", "y"):
                for axis in (0, 1):
                    sample = _warp_samples(
                        size, component, axis, amplitude=11.0, cycles=cycles,
                        phase=1.1, cosine=cosine)
                    assert_smooth_across_cut(
                        sample, amplitude=size,
                        difference=_toroidal_difference(size))


def test_domain_warp_keeps_the_cross_axis_driver():
    """mx must be driven by y and my by x; driving with itself is a defect."""
    size = 96
    # a dense continuous grid so the partial derivatives are unambiguous
    yy, xx = np.meshgrid(np.linspace(0, size, size, endpoint=False),
                         np.linspace(0, size, size, endpoint=False),
                         indexing="ij")

    mx = _warp_axis(xx, yy, size, 11.0, 2, 0.4)
    my = _warp_axis(yy, xx, size, 9.0, 1, 1.3)

    # scaled to a toroidal displacement so the %-wrap does not hide a bend
    dx = _toroidal_difference(size)(mx, xx)
    dy = _toroidal_difference(size)(my, yy)

    # mx is x plus a wave of y: the offset is constant along x, varies in y
    assert np.ptp(dx, axis=1).max() < 1e-9          # constant along x
    assert np.ptp(dx, axis=0).min() > 1.0           # varies along y
    # my is y plus a wave of x: the offset is constant along y, varies in x
    assert np.ptp(dy, axis=0).max() < 1e-9
    assert np.ptp(dy, axis=1).min() > 1.0


def test_structure_warp_bends_across_axes():
    """Production path: vary_structure must not squeeze along the base axis.

    The source encodes y as a wave. Before the warp every row is constant
    along x; a cross-axis warp (x sampled as a function of y) makes each row
    vary along x. A self-driven warp leaves the rows constant, which is the
    axis-aligned squeeze this guards against.
    """
    size = 128
    yy, xx = np.mgrid[0:size, 0:size].astype(np.float32)

    y_wave = (0.5 + 0.5 * np.cos(2 * np.pi * yy / size))[..., None].repeat(3, -1)
    assert np.ptp(y_wave[..., 0], axis=1).max() == 0.0   # rows are flat
    warped = vary_structure(y_wave, "sandstone")        # pebble: warp only
    along_x = np.ptp(warped[..., 0], axis=1)
    assert along_x.max() > 0.05, "no cross-axis displacement of y"

    x_wave = (0.5 + 0.5 * np.cos(2 * np.pi * xx / size))[..., None].repeat(3, -1)
    assert np.ptp(x_wave[..., 0], axis=0).max() == 0.0   # columns are flat
    warped = vary_structure(x_wave, "sandstone")
    along_y = np.ptp(warped[..., 0], axis=0)
    assert along_y.max() > 0.05, "no cross-axis displacement of x"


def test_striations_are_smooth_across_both_cuts():
    """The oblique striation plane wave repeats in both axes."""
    size = 96
    line = np.arange(size, dtype=np.float64)
    kx, ky = _integer_wavevector(0.7, 14)
    assert isinstance(kx, int) and isinstance(ky, int)

    def sample_x(eps, side):
        u = eps if side > 0 else size - eps
        return _striation(np.full((1, 1), u), line[None, :], size,
                          kx, ky, 0.3)

    def sample_y(eps, side):
        u = eps if side > 0 else size - eps
        return _striation(line[:, None], np.full((1, 1), u), size,
                          kx, ky, 0.3)

    assert_smooth_across_cut(sample_x, amplitude=1.0)
    assert_smooth_across_cut(sample_y, amplitude=1.0)


# ------------------------------------------------------------------
# illumination
# ------------------------------------------------------------------
def _flat_bed(size):
    height = np.ones((size, size), np.float32)
    ids = np.full((size, size), -1, np.int32)
    colours = np.array([0], np.int32)
    tints = np.array([1.0], np.float32)
    mask = np.zeros((size, size), np.float32)
    spec = replace(MATERIAL_SPECS["sediment"], strata=0.0, detail_gain=0.0)
    return _bed_albedo(height, ids, colours, tints, mask, spec,
                       {"bake": 1.0}, np.random.default_rng(0))[0]


def test_sky_illumination_is_smooth_across_both_cuts():
    """The illumination field itself repeats with whole cycles in both axes."""
    size = 96
    line = np.arange(size, dtype=np.float64)

    def sample_x(eps, side):
        u = eps if side > 0 else size - eps
        return sky_illumination(np.full((1, 1), u), line[None, :])

    def sample_y(eps, side):
        u = eps if side > 0 else size - eps
        return sky_illumination(line[:, None], np.full((1, 1), u))

    assert_smooth_across_cut(sample_x, amplitude=1.0)
    assert_smooth_across_cut(sample_y, amplitude=1.0)


def test_bed_albedo_uses_the_periodic_illumination():
    """The generated bed must carry sky_illumination, not an inline formula.

    With a flat bed and no strata or grain, the albedo is the constant bed
    colour times the illumination factor. Dividing it back out must leave a
    constant; an inline `x + 0.65y` field leaves a varying ratio and a step at
    the cut.
    """
    size = 64
    albedo = _flat_bed(size)
    yy, xx = np.mgrid[0:size, 0:size].astype(np.float64) / size
    sky = sky_illumination(xx, yy)

    lum_factor = 0.90 + 0.14 * sky
    for channel, denominator in ((0, lum_factor), (1, lum_factor),
                                 (2, lum_factor * (1.02 - 0.06 * sky))):
        ratio = albedo[..., channel] / denominator
        assert np.ptp(ratio) / max(float(np.mean(ratio)), 1e-6) < 1e-5

    # and the finished bed is smooth across both cuts: the wrap cut must look
    # like an ordinary interior cut, not like a step
    lum = albedo @ np.array([0.2126, 0.7152, 0.0722])
    for axis in (0, 1):
        interior = np.abs(np.diff(lum, axis=axis)).mean(axis=1 - axis)
        wrap = np.abs(np.take(lum, 0, axis=axis)
                      - np.take(lum, -1, axis=axis)).mean()
        assert wrap <= 1.01 * np.max(interior), (axis, wrap, np.max(interior))


# ------------------------------------------------------------------
# stretched Voronoi
# ------------------------------------------------------------------
def _exhaustive_band(sites_all, size, stretch, rows, columns):
    """d2-d1 for the given pixels using every site, toroidally wrapped."""
    rr, cc = np.meshgrid(rows, columns, indexing="ij")
    query = np.stack([rr, cc], -1).astype(np.float32)[..., None, :]
    distance = _toroidal_site_distance(query, sites_all.reshape(1, 1, -1, 2),
                                       size, stretch)
    two = np.partition(distance, 1, axis=-1)[..., :2]
    return two[..., 1] - two[..., 0]


@pytest.mark.parametrize("stretch", [0.8, 1.0, 1.2, 1.6, 2.0, 2.5])
def test_stretched_voronoi_covers_the_supported_range(stretch):
    """The candidate window is sufficient from stretch 0.8 through 2.5."""
    size, cells = 48, 7
    sites, _ = _voronoi_sites(size, np.random.default_rng(11), cells)
    band, _ = _voronoi_fields(size, np.random.default_rng(11), cells,
                              stretch)
    expected = _exhaustive_band(sites, size, stretch, np.arange(size),
                                np.arange(size))
    assert np.array_equal(band, expected)


def test_stretched_voronoi_matches_all_sites():
    """The windowed candidate search must reproduce an exhaustive search."""
    size, cells, stretch = 64, 9, 2.3
    seed = 5
    sites, _ = _voronoi_sites(size, np.random.default_rng(seed), cells)

    band, _ = _voronoi_fields(size, np.random.default_rng(seed), cells,
                              stretch)
    expected = _exhaustive_band(sites, size, stretch, np.arange(size),
                                np.arange(size))
    assert np.array_equal(band, expected)


def test_stretched_voronoi_crosses_the_coal_cut():
    """The production `coal` flake draw must agree with all sites at the cut.

    Replays the real draw (cells 12, stretch 2.27848) and compares the rows on
    both sides of the wrap; with the old one-ring window the nearest-two
    candidate set changed across the cut (1.35100 vs 22.82100).
    """
    size = 512
    rng = np.random.default_rng(h32("coal") ^ 0x7EC4)
    rng.uniform(5, 14)
    rng.uniform(5, 14)
    rng.uniform(1.2, 2.8)
    rng.uniform(1.2, 2.8)
    rng.uniform(0, 6.3)
    rng.uniform(0, 6.3)
    cells = int(rng.integers(8, 14))
    stretch = float(rng.uniform(1.6, 2.5))
    assert cells == 12
    assert stretch == pytest.approx(2.2784777845186275)

    state = copy.deepcopy(rng.bit_generator.state)
    site_rng = np.random.default_rng()
    site_rng.bit_generator.state = state
    sites, _ = _voronoi_sites(size, site_rng, cells)
    band, _ = _voronoi_fields(size, rng, cells, stretch)

    for row in (0, 1, size - 2, size - 1):
        expected = _exhaustive_band(sites, size, stretch, [row],
                                    np.arange(size))[0]
        assert np.array_equal(band[row], expected), row


# ------------------------------------------------------------------
# resampling
# ------------------------------------------------------------------
def test_wrap_resize_is_translation_equivariant():
    """Resampling must see the neighbours across the wrap cut.

    A factor-2 resample of a tile rolled by two pixels must equal the roll of
    the resized tile by one pixel on both axes. A clamped Lanczos kernel fails
    this by the full byte range at the border.
    """
    rng = np.random.default_rng(0)
    source = np.round(rng.random((64, 64)) * 255).astype(np.uint8)

    resized = _wrap_resize(source, 32)
    assert np.array_equal(_wrap_resize(np.roll(source, 2, axis=1), 32),
                          np.roll(resized, 1, axis=1))
    assert np.array_equal(_wrap_resize(np.roll(source, 2, axis=0), 32),
                          np.roll(resized, 1, axis=0))
    assert resized.shape == (32, 32)
    assert np.array_equal(_wrap_resize(resized, 32), resized)


# ------------------------------------------------------------------
# VAE boundary
# ------------------------------------------------------------------
def _small_vae():
    """A tiny SDXL-shaped VAE with random weights (structure is what matters)."""
    torch = pytest.importorskip("torch")
    pytest.importorskip("diffusers")
    from diffusers import AutoencoderKL

    torch.manual_seed(0)
    return AutoencoderKL(
        block_out_channels=[8, 16, 16, 16], in_channels=3, out_channels=3,
        latent_channels=4, down_block_types=["DownEncoderBlock2D"] * 4,
        up_block_types=["UpDecoderBlock2D"] * 4, layers_per_block=1,
        norm_num_groups=8, sample_size=64)


def _periodic_image(torch, size=64):
    yy, xx = torch.meshgrid(torch.arange(size, dtype=torch.float32),
                            torch.arange(size, dtype=torch.float32),
                            indexing="ij")
    image = torch.stack([
        torch.sin(2 * torch.pi * xx / size),
        torch.cos(2 * torch.pi * yy / size),
        0.5 + 0.5 * torch.sin(2 * torch.pi * (xx + yy) / size)], 0)
    return (image[None] * 0.8)


def _vae_round_trip(vae, x, shift, dims):
    import torch
    with torch.inference_mode():
        latent = vae.encode(x).latent_dist.mean
        image = vae.decode(latent).sample
        rolled_latent = vae.encode(torch.roll(x, shift, dims)).latent_dist.mean
        rolled_image = vae.decode(torch.roll(latent, 1, dims)).sample
    return latent, image, rolled_latent, rolled_image


def test_vae_encode_is_periodic():
    """Encoding a stride-aligned rolled image must roll the posterior mean."""
    torch = pytest.importorskip("torch")
    from forge.diffusion.sampler import make_circular_vae

    vae = _small_vae()
    make_circular_vae(vae)
    vae = vae.eval()
    x = _periodic_image(torch)

    for dims in (-1, -2):
        latent, _, rolled_latent, _ = _vae_round_trip(vae, x, 8, dims)
        assert torch.allclose(rolled_latent, torch.roll(latent, 1, dims),
                              atol=1e-4)


def test_vae_decode_is_periodic():
    """Decoding a rolled latent must roll the image by the stride."""
    torch = pytest.importorskip("torch")
    from forge.diffusion.sampler import make_circular_vae

    vae = _small_vae()
    make_circular_vae(vae)
    vae = vae.eval()
    x = _periodic_image(torch)

    for dims in (-1, -2):
        latent, image, _, _ = _vae_round_trip(vae, x, 8, dims)
        rolled_image = vae.decode(torch.roll(latent, 1, dims)).sample
        assert torch.allclose(rolled_image, torch.roll(image, 8, dims),
                              atol=1e-4)


def test_vae_oracle_rejects_the_raw_encoder():
    """A negative control: circular convs alone must still fail the oracle."""
    torch = pytest.importorskip("torch")
    from forge.diffusion.sampler import make_circular_convs

    vae = _small_vae().eval()
    # circular convs only: the decoder is fine, the zero-padded downsamplers
    # still break the encoder across the cut
    make_circular_convs(vae)
    x = _periodic_image(torch)
    latent, _, rolled_latent, _ = _vae_round_trip(vae, x, 8, -1)
    assert not torch.allclose(rolled_latent, torch.roll(latent, 1, -1),
                              atol=1e-4)
