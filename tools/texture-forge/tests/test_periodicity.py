"""Periodicity oracles for the fields that build a tile.

Every shipped texture is sampled with wrap addressing, so each generated field
must be a continuous function on the torus. These oracles check continuity and
one-sided smoothness *across the wrap cut* rather than comparing the first and
last texel: adjacent texels across the cut are a normal pixel apart, and a
periodic sawtooth with a step also satisfies "the field repeats".

The cut oracle reports which check rejected a field, and it is exercised by
controls on both sides: a sawtooth (value gap), a triangle kink (slope) and a
smooth symmetric peak (must pass).
"""

import copy
from dataclasses import replace
from pathlib import Path

import numpy as np
import pytest
from PIL import Image

from forge.channels.albedo import _wrap_resize
from forge.generation import authored_surface_base
from forge.structure import (
    _integer_cycles,
    _integer_wavevector,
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
class CutDiscontinuity(AssertionError):
    """A field fails the cut oracle; `reason` names the check that rejected it."""

    def __init__(self, reason, detail):
        super().__init__(f"cut {reason}: {detail}")
        self.reason = reason


def _toroidal_difference(size: int):
    """Shortest toroidal difference, for fields whose values are positions."""
    def difference(a, b):
        return (a - b + size / 2.0) % size - size / 2.0
    return difference


def assert_smooth_across_cut(sample, *, amplitude, slope_scale=1.0,
                             eps=EPSILONS, difference=None, slope_rtol=1e-2):
    """Assert `sample` is a continuous, C1 function across the wrap cut.

    `sample(epsilon, side)` returns the field `epsilon` away from the cut on
    that side (+1 above, -1 below); `sample(0.0, 0)` is the cut itself. The
    value gap at the smallest epsilon must be negligible; if the coarsest gap
    is meaningful it must also shrink. The one-sided slopes at the smallest
    epsilon must agree within `slope_rtol * slope_scale`, with an absolute
    floor near a zero derivative so a smooth symmetric peak is accepted. A
    field with a step fails on the value gap; a continuous kink fails on the
    slope.
    """
    subtract = difference or (lambda a, b: a - b)
    gap_tolerance = 1e-3 * amplitude

    gaps = [float(np.max(np.abs(subtract(sample(e, 1), sample(e, -1)))))
            for e in eps]
    if gaps[-1] > gap_tolerance:
        raise CutDiscontinuity("value gap", gaps)
    # a symmetric field is already gap-free at every epsilon; only require a
    # shrinking gap when the coarse sample actually leaves one
    if gaps[0] > gap_tolerance and gaps[-1] >= 0.5 * gaps[0]:
        raise CutDiscontinuity("value gap not shrinking", gaps)

    e = eps[-1]
    centre = sample(0.0, 0)
    right = subtract(sample(e, 1), centre) / e
    left = subtract(centre, sample(e, -1)) / e
    mismatch = float(np.max(np.abs(right - left)))
    tolerance = (slope_rtol + 1e-4) * slope_scale
    if mismatch > tolerance:
        raise CutDiscontinuity("slope", (mismatch, tolerance))


def test_cut_oracle_rejects_a_sawtooth_on_the_value_gap():
    """A periodic sawtooth steps at the cut: the value check must reject it."""
    size = 64

    def sawtooth(eps, side):
        u = eps if side > 0 else size - eps
        return np.full((1, size), (u % size) / size)

    with pytest.raises(CutDiscontinuity) as caught:
        assert_smooth_across_cut(sawtooth, amplitude=1.0)
    assert caught.value.reason == "value gap"


def test_cut_oracle_rejects_a_kink_on_the_slope():
    """A triangle wave has no gap but disagrees in slope at the cut."""
    size = 64

    def triangle(eps, side):
        u = eps if side > 0 else size - eps
        phase = (u % size) / size
        return np.full((1, size), 1.0 - abs(2.0 * phase - 1.0))

    with pytest.raises(CutDiscontinuity) as caught:
        assert_smooth_across_cut(triangle, amplitude=1.0)
    assert caught.value.reason == "slope"


def test_cut_oracle_accepts_a_smooth_symmetric_peak():
    """A cosine peaking on the cut has no gap and a vanishing slope: pass."""
    size = 64

    def peak(eps, side):
        u = eps if side > 0 else size - eps
        return np.full((1, size), np.cos(2.0 * np.pi * (u % size) / size))

    assert_smooth_across_cut(peak, amplitude=1.0)

    constant = np.full((1, size), 0.25)
    assert_smooth_across_cut(lambda eps, side: constant, amplitude=1.0)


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


def _warp_slope_scale(size, amplitude, cycles):
    return 1.0 + 2.0 * np.pi * amplitude * cycles / size


def test_domain_warp_maps_are_smooth_across_both_cuts():
    """x bends as a function of y (and y as a function of x), whole cycles."""
    size = 96
    amplitude = 11.0
    for cycles in (_integer_cycles(1.2), _integer_cycles(2.8)):
        for cosine in (False, True):
            for component in ("x", "y"):
                for axis in (0, 1):
                    sample = _warp_samples(
                        size, component, axis, amplitude=amplitude,
                        cycles=cycles, phase=1.1, cosine=cosine)
                    assert_smooth_across_cut(
                        sample, amplitude=size,
                        slope_scale=_warp_slope_scale(size, amplitude, cycles),
                        difference=_toroidal_difference(size))


def test_billow_warp_maps_are_smooth_across_both_cuts():
    """The billow warp uses the same maps with a cosine y-driver."""
    size = 96
    amplitude = 26.0
    for cycles in (1, 2, 3):
        for component in ("x", "y"):
            for axis in (0, 1):
                sample = _warp_samples(
                    size, component, axis, amplitude=amplitude,
                    cycles=cycles, phase=-0.7, cosine=(component == "y"))
                assert_smooth_across_cut(
                    sample, amplitude=size,
                    slope_scale=_warp_slope_scale(size, amplitude, cycles),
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

    slope_scale = np.pi * max(kx, ky) / size
    assert_smooth_across_cut(sample_x, amplitude=1.0, slope_scale=slope_scale)
    assert_smooth_across_cut(sample_y, amplitude=1.0, slope_scale=slope_scale)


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

    assert_smooth_across_cut(sample_x, amplitude=1.0, slope_scale=np.pi)
    assert_smooth_across_cut(sample_y, amplitude=1.0, slope_scale=np.pi)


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


@pytest.mark.parametrize("cells", [4, 7])
@pytest.mark.parametrize("stretch", [0.8, 1.0, 1.2, 1.6, 2.0, 2.5])
def test_stretched_voronoi_covers_the_supported_range(cells, stretch):
    """The candidate window is sufficient from stretch 0.8 through 2.5.

    Four cells makes the window wider than the grid at the upper stretches,
    which is the duplicate-site case.
    """
    size = 48
    sites, _ = _voronoi_sites(size, np.random.default_rng(11), cells)
    band, _ = _voronoi_fields(size, np.random.default_rng(11), cells,
                              stretch)
    expected = _exhaustive_band(sites, size, stretch, np.arange(size),
                                np.arange(size))
    assert np.array_equal(band, expected)


def test_voronoi_window_deduplicates_wrapped_cells():
    """A window wider than the grid must not count the same site twice.

    size 48, four cells, stretch 1.79, seed 0: enumerating wrapped offsets
    without deduping returns one physical site as both nearest and
    second-nearest at (0, 0), so d2 - d1 collapses to 0 where the distinct
    sites give 0.1315794.
    """
    size, cells, stretch, seed = 48, 4, 1.79, 0
    sites, _ = _voronoi_sites(size, np.random.default_rng(seed), cells)
    band, _ = _voronoi_fields(size, np.random.default_rng(seed), cells,
                              stretch)
    assert band[0, 0] == pytest.approx(0.1315794, abs=1e-6)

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
# authored-base enlargement
# ------------------------------------------------------------------
def _y_cut(image):
    lum = (image.astype(np.float32) / 255.0) @ np.array([0.2126, 0.7152, 0.0722])
    cuts = np.abs(np.diff(lum, axis=0)).mean(axis=1)
    wrap = float(np.abs(lum[0] - lum[-1]).mean())
    return wrap, cuts


def _assert_wrap_extensive(image, source, size=512):
    clamped = np.asarray(Image.fromarray(source).resize(
        (size, size), Image.Resampling.BICUBIC))
    wrapped_wrap, wrapped_cuts = _y_cut(image)
    clamped_wrap, _ = _y_cut(clamped)
    seams = np.concatenate([
        wrapped_cuts[b - 1:b + 2] for b in (size // 4, size // 2, 3 * size // 4)
    ])

    assert image.shape == clamped.shape == (size, size, 3)
    assert wrapped_wrap <= seams.max(), (wrapped_wrap, seams.max())
    assert wrapped_wrap < 0.5 * clamped_wrap, (wrapped_wrap, clamped_wrap)
    assert clamped_wrap > seams.max(), (clamped_wrap, seams.max())


def test_authored_base_enlargement_is_wrap_extensive(tmp_path, monkeypatch):
    """The 128->512 authored-base resize must not clamp at the wrap cut.

    The production writer draws the masonry tile; `authored_surface_base`
    enlarges it. A clamped bicubic freezes the edge row while its neighbour
    blends, so the first and last output rows differ; the wrapped resize
    continues the drawing across the cut. The interior mortar courses are the
    periodic analogues of the wrap cut, so the enlarged wrap must land inside
    their range.
    """
    repo = Path(__file__).resolve().parents[3]
    wrapped = np.round(authored_surface_base(
        repo, tmp_path / "wrapped", "masonry", 512) * 255).astype(np.uint8)
    with Image.open(tmp_path / "wrapped" / "textures" / "masonry.png") as image:
        source = np.asarray(image.convert("RGB"), dtype=np.uint8)

    _assert_wrap_extensive(wrapped, source)

    # Wiring control: the same production call, with only its resample clamped,
    # must fail the oracle; restoring the wrapped resample must pass again.
    import forge.generation as generation

    def clamped_resize(rgb, size, resample):
        return np.asarray(Image.fromarray(rgb).resize((size, size), resample))

    with monkeypatch.context() as patch:
        patch.setattr(generation, "_wrap_resize", clamped_resize)
        reverted = np.round(authored_surface_base(
            repo, tmp_path / "reverted", "masonry", 512) * 255).astype(np.uint8)
        with pytest.raises(AssertionError):
            _assert_wrap_extensive(reverted, source)

    restored = np.round(authored_surface_base(
        repo, tmp_path / "restored", "masonry", 512) * 255).astype(np.uint8)
    _assert_wrap_extensive(restored, source)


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


def _centre_tap_downsample():
    torch = pytest.importorskip("torch")
    pytest.importorskip("diffusers")
    from diffusers.models.downsampling import Downsample2D

    module = Downsample2D(1, use_conv=True, padding=0)
    with torch.no_grad():
        module.conv.weight.zero_()
        module.conv.weight[0, 0, 1, 1] = 1.0
        module.conv.bias.zero_()
    return module


@pytest.mark.parametrize("extent", [8, 9])
def test_vae_downsampler_keeps_the_conv_phase(extent):
    """The wrapped extension must not shift the kernel's sampling grid.

    A centre tap makes the phase explicit: the original right/bottom extension
    samples input (1, 1) first for both extents, and a 9-wide input yields 4
    outputs. The reviewed rebuild (symmetric circular padding) started at
    (0, 0) and turned 9 into 5 outputs.
    """
    torch = pytest.importorskip("torch")
    from forge.diffusion.sampler import make_wrapped_downsamplers

    x = torch.arange(extent * extent, dtype=torch.float32).reshape(
        1, 1, extent, extent)
    reference = _centre_tap_downsample()(x)

    module = _centre_tap_downsample()
    wrapped, expected = make_wrapped_downsamplers(module)
    assert (wrapped, expected) == (1, 1)

    got = module(x)
    assert tuple(got.shape) == tuple(reference.shape)
    assert got[0, 0, 0, 0].item() == float(extent + 1)   # input (1, 1)
    assert torch.equal(got, reference)      # a centre tap never reads the extension


@pytest.mark.parametrize("extent", [8, 9])
def test_vae_downsampler_extension_is_circular(extent):
    """The extension is circular and touches only the appended rows/columns."""
    torch = pytest.importorskip("torch")
    pytest.importorskip("diffusers")
    import torch.nn.functional as F
    from diffusers.models.downsampling import Downsample2D
    from forge.diffusion.sampler import make_wrapped_downsamplers

    torch.manual_seed(0)
    module = Downsample2D(1, use_conv=True, padding=0)
    x = torch.randn(1, 1, extent, extent)
    zero_extension = module(x)

    explicit = module.conv(F.pad(x, (0, 1, 0, 1), mode="circular"))
    zero_pad = module.conv(F.pad(x, (0, 1, 0, 1), mode="constant"))
    # the module is exactly "right/bottom extension + its own convolution", so
    # swapping only the extension is a like-for-like replacement
    assert torch.equal(zero_pad, zero_extension)

    make_wrapped_downsamplers(module)
    got = module(x)

    assert tuple(got.shape) == tuple(zero_extension.shape)
    # bit-exact against the explicit composition: the wrapped forward is
    # circular-pad then the untouched convolution, nothing else
    assert torch.equal(got, explicit)

    if extent % 2 == 0:
        # the last output row/column reads the appended extension
        assert torch.equal(got[..., :-1, :-1], zero_extension[..., :-1, :-1])
        assert not torch.allclose(got[..., -1, :], zero_extension[..., -1, :])
        assert not torch.allclose(got[..., :, -1], zero_extension[..., :, -1])
    else:
        # an odd extent leaves the appended row/column unsampled
        assert torch.equal(got, zero_extension)


def test_vae_downsampler_rejects_the_symmetric_rebuild():
    """Negative control: the reviewed rebuild shifted phase and changed extent."""
    torch = pytest.importorskip("torch")
    from diffusers.models.downsampling import Downsample2D

    for extent in (8, 9):
        reference = Downsample2D(1, use_conv=True, padding=0)
        with torch.no_grad():
            reference.conv.weight.zero_()
            reference.conv.weight[0, 0, 1, 1] = 1.0
            reference.conv.bias.zero_()
        rebuilt = torch.nn.Conv2d(1, 1, 3, 2, 1, padding_mode="circular")
        rebuilt.weight.data.copy_(reference.conv.weight.data)
        rebuilt.bias.data.copy_(reference.conv.bias.data)

        x = torch.arange(extent * extent, dtype=torch.float32).reshape(
            1, 1, extent, extent)
        with torch.inference_mode():
            shifted = rebuilt(x)
        assert shifted[0, 0, 0, 0].item() == 0.0    # phase moved to (0, 0)
        assert shifted.shape[-1] == (4 if extent == 8 else 5)


def test_circular_patch_fails_closed_without_a_handled_downsampler():
    """A VAE-shaped object with no expected downsampler must not pass."""
    torch = pytest.importorskip("torch")
    from forge.diffusion.sampler import _require_wrapped

    class _Pipe:
        def __init__(self):
            self.unet = torch.nn.Conv2d(1, 1, 3, 1, 1)
            self.vae = torch.nn.Conv2d(1, 1, 3, 1, 1)

    with pytest.raises(RuntimeError):
        _require_wrapped(_Pipe())


def test_vae_downsampler_rejects_an_unsupported_norm():
    """An inner norm keeps its zero extension: reject it by name, change nothing.

    A mixed module (one plain downsampler plus one `ln_norm` downsampler) must
    fail closed before any module is wrapped, and the message must name the
    unsupported module rather than quietly shrinking the denominator.
    """
    torch = pytest.importorskip("torch")
    pytest.importorskip("diffusers")
    from diffusers.models.downsampling import Downsample2D
    from forge.diffusion.sampler import _require_wrapped, make_wrapped_downsamplers

    holder = torch.nn.ModuleDict({
        "plain": Downsample2D(4, use_conv=True, padding=0),
        "normed": Downsample2D(4, use_conv=True, padding=0,
                               norm_type="ln_norm"),
    })

    with pytest.raises(RuntimeError, match="normed"):
        make_wrapped_downsamplers(holder)

    # fail closed before mutating: the plain module keeps its own forward
    assert "forward" not in holder["plain"].__dict__
    assert not hasattr(holder["plain"], "_ppr_wrapped_extension")
    assert holder["plain"].padding == 0

    class _Pipe:
        def __init__(self):
            self.unet = torch.nn.Conv2d(1, 1, 3, 1, 1)
            self.vae = holder

    with pytest.raises(RuntimeError, match="normed"):
        _require_wrapped(_Pipe())


def test_vae_patch_is_repeatable_and_not_double_padded():
    """A second patch must report the same totals and not extend twice."""
    torch = pytest.importorskip("torch")
    from forge.diffusion.sampler import _require_wrapped, make_circular_vae

    vae = _small_vae().eval()
    first = make_circular_vae(vae)
    assert first[1] == first[2] == 3

    x = _periodic_image(torch)
    with torch.inference_mode():
        before = vae.encode(x).latent_dist.mean

    second = make_circular_vae(vae)
    assert second[1:] == first[1:]        # final-state totals, not mutations

    with torch.inference_mode():
        after = vae.encode(x).latent_dist.mean
    assert torch.equal(before, after)     # a double extension would shift this

    class _Pipe:
        def __init__(self):
            self.unet = torch.nn.Conv2d(1, 1, 3, 1, 1)
            self.vae = vae

    pipe = _Pipe()
    _require_wrapped(pipe)
    _require_wrapped(pipe)                # verification is repeatable too


def test_img2img_is_cached_only_after_verification(monkeypatch):
    """A failed img2img setup must not leave an unverified pipeline cached."""
    torch = pytest.importorskip("torch")
    import sys
    import types
    from forge.diffusion.sampler import Sampler

    class Downsample2D(torch.nn.Module):
        def __init__(self):
            super().__init__()
            self.use_conv = True
            self.padding = 0
            self.norm = None
            self.conv = torch.nn.Conv2d(4, 4, 3, 2, 0)

    class _Pipeline:
        def __init__(self, vae):
            self.unet = torch.nn.Conv2d(1, 1, 3, 1, 1)
            self.vae = vae

        def set_progress_bar_config(self, disable=True):
            pass

    built = []

    class _Factory:
        @staticmethod
        def from_pretrained(*args, **kwargs):
            return built.pop(0)

    fake = types.ModuleType("diffusers")
    fake.AutoPipelineForImage2Image = _Factory
    monkeypatch.setitem(sys.modules, "diffusers", fake)

    sampler = object.__new__(Sampler)
    sampler.ctx = types.SimpleNamespace(
        has_cuda=False, low_vram=False, key_dir=lambda: "unused")
    sampler.seamless = True
    sampler.t2i = object()
    sampler.i2i = None

    built.append(_Pipeline(torch.nn.Conv2d(1, 1, 3, 1, 1)))   # no downsampler
    with pytest.raises(RuntimeError):
        sampler._get_i2i()
    assert sampler.i2i is None            # failure is not cached

    good = _Pipeline(torch.nn.ModuleDict({"down": Downsample2D()}))
    built.append(good)
    assert sampler._get_i2i() is good     # verified pipeline is cached
