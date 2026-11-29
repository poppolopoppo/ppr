"""Regression tests for the v11 channel contract.

Runs without pytest: `.venv/bin/python tests/test_v11_channels.py`.
Covers low/mid restoration, chromatic mineral relief, the 256px tile size, per-material material IDs, the roughness profiles
(gems glossy, rocks rough, wet moss smoothed) and the pinned adoption gate.
"""
import os
import sys

import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(HERE))
sys.path.insert(0, HERE)

import ppr_export_stylized as E
from forge.diffusion.channels import _wrap_gauss_np, roughness_from_albedo
import test_shading_inversion as T


def test_tile_size() -> None:
    assert E.TEX_SIZE == 256


def test_material_ids_unique() -> None:
    rgb = list(E._MATERIAL_ID_RGB.values())
    assert len(rgb) == 63
    assert len(set(rgb)) == 63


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


def test_pinned_adoption() -> None:
    I, rho, _, _, _, h0 = T.build_case()
    h, info = E.adopt_height("emerald", I, rho, h0, 0.22, pinned=True)
    assert info["adopted"] is True and info["pinned"] is True
    h2, info2 = E.adopt_height("basalt", I, rho, h0, 0.22, pinned=False,
                               restore_lowmid=True)
    assert info2["adopted"] is False
    assert not info2["lowmid_restored"] and not info2["mineral_relief"]
    from forge.diffusion.shading_inversion import relight_corr
    assert abs(info2["corr_out"] - relight_corr(h2, I, rho)) < 1e-3
    assert np.allclose(h2, h0 - h0.mean())
    assert E.ADOPTED_V10 <= set(E.FAMILY_OF)
    assert len(E.ADOPTED_V10) == 22


def test_lowmid_restore() -> None:
    """Adopted heights must take low/mid shape from v6 and keep solved highs."""
    from forge.diffusion.shading_inversion import normal_magnitude
    y, x = np.mgrid[0:256, 0:256].astype(np.float32)
    th = 2.0 * np.pi / 256.0
    v6 = (0.8 * np.sin(th * (1 * x + 1 * y))
          + 0.5 * np.sin(th * (2 * x - 1 * y) + 0.6)
          + 0.15 * np.sin(th * (6 * x + 4 * y) + 1.1)).astype(np.float32)
    solved = (0.9 * np.cos(th * (1 * x - 2 * y))          # spurious low band
              + 0.4 * np.sin(th * (32 * x + 20 * y) + 0.3))  # high detail
    out = E._restore_lowmid(solved, v6, sigma=8.0)
    lo_out = _wrap_gauss_np(out, 8.0)
    lo_v6 = _wrap_gauss_np(v6, 8.0)
    hi_out = out - lo_out
    hi_solved = solved - _wrap_gauss_np(solved, 8.0)
    assert np.corrcoef(lo_out.ravel(), lo_v6.ravel())[0, 1] > 0.98
    assert np.corrcoef(hi_out.ravel(), hi_solved.ravel())[0, 1] > 0.90
    mag = normal_magnitude(solved)
    assert abs(normal_magnitude(out) - mag) < 0.02 * max(mag, 1e-3)
    assert np.array_equal(out, E._restore_lowmid(solved, v6, sigma=8.0))
    shifted = E._restore_lowmid(np.roll(solved, (19, 31), (0, 1)),
                                  np.roll(v6, (19, 31), (0, 1)))
    assert np.allclose(shifted, np.roll(out, (19, 31), (0, 1)), atol=1e-5)
    assert np.isfinite(E._restore_lowmid(solved, np.zeros_like(v6))).all()


def main() -> int:
    test_tile_size()
    test_material_ids_unique()
    test_roughness_profiles()
    test_muck_wet_sheen()
    test_pinned_adoption()
    test_lowmid_restore()
    test_chromatic_mineral_relief()
    test_adopted_chromatic_vein()
    print("PASS test_v11_channels")
    return 0




def test_chromatic_mineral_relief():
    # Equal luminance matrix/ore isolates colour-only decals from shading.
    y, x = np.mgrid[:256, :256]
    mask = ((x > 70) & (x < 180) & (y > 60) & (y < 190))
    a = np.full((256, 256, 3), 0.3, np.float32)
    a[mask] = [0.10, (0.3 - 0.2126 * 0.10 - 0.0722 * 0.10) / 0.7152, 0.10]
    h = E._mineral_height(a, a, np.zeros((256, 256), np.float32))
    assert h[90:160, 100:150].mean() > h[10:40, 10:40].mean() + 0.1
    n = E.normal_rgba(a, 256, h=h, calibrate=False)[..., :3]
    assert np.abs(n[80:170, 68:74, :2].astype(float) - 127.5).max() > 15
    assert np.array_equal(h, E._mineral_height(a, a, np.zeros_like(h)))
    shifted = E._mineral_height(np.roll(a, (17, 33), (0, 1)),
                                 np.roll(a, (17, 33), (0, 1)), np.zeros_like(h))
    assert np.allclose(shifted, np.roll(h, (17, 33), (0, 1)), atol=1e-5)
    substrate = np.sin(x * 2.0 * np.pi / 8).astype(np.float32)
    face = E._mineral_height(a, a, substrate)
    interior = np.s_[85:160, 90:160]
    assert face[interior].std() < 0.5 * substrate[interior].std()

    source = a * (1.0 + 0.2 * np.sin(x * 2.0 * np.pi / 32))[..., None]
    faceted = E._mineral_height(source, a, np.zeros_like(h))
    plain = E._mineral_height(a, a, np.zeros_like(h))
    assert faceted[interior].std() > plain[interior].std() + 0.01

    flat = np.full_like(a, 0.3)
    assert np.allclose(E._mineral_height(flat, flat, np.zeros_like(h)), 0)


def test_adopted_chromatic_vein():
    # uranium_ore is a SIGNATURE vein (v14), so adopt_height routes it
    # through `_mineral_height(recessed=True)`: the chromatic strip fills
    # the cavity floor slightly BELOW the surrounding rock face, with a
    # resolvable boundary slope, instead of bulging out of it. Measured
    # against the raised crystal path on these inputs (strip-vs-matrix
    # +0.495, boundary deviation 44.5, magnitude 0.0039), the recess gives
    # -0.122, 13.5 and 0.00097: the pinned dip (0.5*amplitude vs the
    # bulge's 2.0*amplitude) is shallower by design, so the thresholds sit
    # between the recess and a flat field.
    x = np.arange(256)[None, :]
    mask = np.broadcast_to((x > 120) & (x < 127), (256, 256))
    a = np.full((256, 256, 3), 0.3, np.float32)
    a[mask] = [0.10, (0.3 - 0.2126 * 0.10 - 0.0722 * 0.10) / 0.7152, 0.10]
    h, info = E.adopt_height("uranium_ore", a, a, np.zeros((256, 256), np.float32),
                              0.22, pinned=True, restore_lowmid=True)
    assert h[:, 20:40].mean() - h[:, 122:126].mean() > 0.1
    n = E.normal_rgba(a, 256, h=h, calibrate=False)[..., :3]
    assert np.abs(n[:, 119:122, 0].astype(float) - 127.5).max() > 10
    assert info["mineral_relief"] and info["lowmid_restored"]
    assert info["recessed_vein"]
    assert 0.0005 < info["magnitude"] < 0.1
    assert np.ptp(h) < 1.0


if __name__ == "__main__":
    raise SystemExit(main())
