"""Periodicity oracles for the procedural primitives that build a tile.

Each oracle evaluates the primitive at coordinates one full tile apart: a
periodic field must give the same value, because the shipped texture is
sampled with wrap addressing.
"""

import numpy as np
from PIL import Image

from forge.channels.albedo import _wrap_resize
from forge.structure import (
    _integer_cycles,
    _integer_wavevector,
    _striation,
    _tonal_wave,
    _toroidal_site_distance,
    _warp_axis,
)
from pprlib.core import sky_illumination

TOLERANCE = 1e-3


# ------------------------------------------------------------------
# domain warp
# ------------------------------------------------------------------
def test_domain_warp_repeats_after_one_tile():
    """The warp wave must be a whole number of cycles per tile.

    A continuous frequency (e.g. 1.5) flips sign across the wrap cut, so the
    displaced sample jumps and the join is hard; the nearest integer keeps
    the same visual amplitude and range but repeats exactly.
    """
    size = 64
    coord = np.arange(size, dtype=np.float32)[None, :]

    for cycles in (_integer_cycles(1.2), _integer_cycles(2.0),
                   _integer_cycles(2.8)):
        assert cycles == int(cycles) and cycles >= 1
        here = _warp_axis(coord, size, 9.0, cycles, 1.1)
        period_away = _warp_axis(coord + size, size, 9.0, cycles, 1.1)
        assert np.allclose(here, period_away, atol=TOLERANCE)

    # the same oracle through the raw wave, both phases used by the warp
    for cosine in (False, True):
        here = _tonal_wave(coord, size, 2, 0.4, cosine=cosine)
        period_away = _tonal_wave(coord + size, size, 2, 0.4, cosine=cosine)
        assert np.allclose(here, period_away, atol=TOLERANCE)


def test_striation_wavevector_is_integer_and_periodic():
    """The oblique striations use an integer (kx, ky) wavevector."""
    size = 64
    yy, xx = np.mgrid[0:size, 0:size].astype(np.float32)
    kx, ky = _integer_wavevector(0.7, 14)
    assert isinstance(kx, int) and isinstance(ky, int)
    assert kx != 0 or ky != 0

    here = _striation(xx, yy, size, kx, ky, 0.3)
    period_away = _striation(xx + size, yy + size, size, kx, ky, 0.3)
    assert np.allclose(here, period_away, atol=TOLERANCE)


# ------------------------------------------------------------------
# stretched Voronoi
# ------------------------------------------------------------------
def test_stretched_voronoi_uses_the_tile_period():
    """Shortest toroidal displacement first, anisotropic scale second."""
    size = 64
    p = np.array([[[4.0, 4.0]]], np.float32)
    sites = np.array([[[4.0, 60.0]]], np.float32)

    # the short way round the tile is 8 px; stretching y doubles it to 16,
    # while stretching the absolute coordinates first would read 48
    distance = _toroidal_site_distance(p, sites, size, stretch=2.0)
    assert np.allclose(distance, 16.0, atol=TOLERANCE)

    period_away = _toroidal_site_distance(p + size, sites, size, stretch=2.0)
    assert np.allclose(distance, period_away, atol=TOLERANCE)


# ------------------------------------------------------------------
# illumination
# ------------------------------------------------------------------
def test_sky_illumination_repeats_after_one_tile():
    """The illumination band uses an integer wavevector."""
    yy, xx = np.mgrid[0:32, 0:32].astype(np.float32) / 32
    here = sky_illumination(xx, yy)
    period_away = sky_illumination(xx + 1.0, yy + 1.0)
    assert np.allclose(here, period_away, atol=1e-5)


# ------------------------------------------------------------------
# resampling
# ------------------------------------------------------------------
def test_wrap_resize_is_translation_equivariant():
    """Resampling must see the neighbours across the wrap cut.

    A factor-2 resample of a tile rolled by two pixels must equal the roll of
    the resized tile by one pixel. A clamped Lanczos kernel fails this by the
    full byte range at the border.
    """
    rng = np.random.default_rng(0)
    source = np.round(rng.random((64, 64)) * 255).astype(np.uint8)

    resized = _wrap_resize(source, 32)
    rolled_first = _wrap_resize(np.roll(source, 2, axis=1), 32)
    assert np.array_equal(rolled_first, np.roll(resized, 1, axis=1))

    # and it stays a real resize: one tile in, one tile out
    assert resized.shape == (32, 32)
    assert np.array_equal(_wrap_resize(resized, 32), resized)
