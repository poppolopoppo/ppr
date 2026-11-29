import numpy as np

from forge.channels.height import ADOPTED_V10, _mineral_height, _restore_lowmid, adopt_height, decide_adopt
from forge.channels.normal import normal_rgb
from forge.diffusion.channels import _wrap_gauss_np
from forge.diffusion.shading_inversion import normal_magnitude, relight_corr
from forge.structure import FAMILY_OF
from test_shading_inversion import build_case


def test_decide_adopt() -> None:
    assert decide_adopt("emerald", 0.30, 0.10) is True
    assert decide_adopt("emerald", 0.05, 0.10) is False   # degenerate
    assert decide_adopt("basalt", 0.30, 0.10) is False    # no margin
    assert decide_adopt("basalt", 0.62, 0.40) is True
    assert decide_adopt("basalt", 0.45, 0.30) is False    # below 0.5
    # flat fluids/gases must keep v6 even with a strong correlation
    assert decide_adopt("oxygen", 0.90, 0.0) is False
    assert decide_adopt("natural_gas", 0.90, 0.0) is False
    assert decide_adopt("brine", 0.90, 0.0) is False


def test_adopt_height_picks_solved() -> None:
    I, rho, _, _, h_true, h0 = build_case()
    anchor = 0.22
    h, info = adopt_height("emerald", I, rho, h0, anchor)
    assert info["adopted"] is True
    assert abs(float(h.mean())) < 1e-3
    m = normal_magnitude(h)
    assert 0.6 * anchor - 0.01 <= m <= 1.6 * anchor + 0.01, m
    # phase-1 ships the solved field, not the input v6 field
    assert float(np.abs(h - (h0 - h0.mean())).mean()) > 1e-4
    assert abs(info["corr_solved"] - relight_corr(h, I, rho)) < 1e-3


def test_adopt_height_rejects_degenerate() -> None:
    I = np.full((64, 64, 3), 0.5, np.float32)
    rho = I.copy()
    h_v6 = np.zeros((64, 64), np.float32)
    h, info = adopt_height("basalt", I, rho, h_v6, 0.27)
    assert info["adopted"] is False
    assert np.allclose(h, h_v6)


def test_pinned_adoption() -> None:
    I, rho, _, _, _, h0 = build_case()
    h, info = adopt_height("emerald", I, rho, h0, 0.22, pinned=True)
    assert info["adopted"] is True and info["pinned"] is True
    h2, info2 = adopt_height("basalt", I, rho, h0, 0.22, pinned=False,
                               restore_lowmid=True)
    assert info2["adopted"] is False
    assert not info2["lowmid_restored"] and not info2["mineral_relief"]
    from forge.diffusion.shading_inversion import relight_corr
    assert abs(info2["corr_out"] - relight_corr(h2, I, rho)) < 1e-3
    assert np.allclose(h2, h0 - h0.mean())
    assert ADOPTED_V10 <= set(FAMILY_OF)
    assert len(ADOPTED_V10) == 22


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
    out = _restore_lowmid(solved, v6, sigma=8.0)
    lo_out = _wrap_gauss_np(out, 8.0)
    lo_v6 = _wrap_gauss_np(v6, 8.0)
    hi_out = out - lo_out
    hi_solved = solved - _wrap_gauss_np(solved, 8.0)
    assert np.corrcoef(lo_out.ravel(), lo_v6.ravel())[0, 1] > 0.98
    assert np.corrcoef(hi_out.ravel(), hi_solved.ravel())[0, 1] > 0.90
    mag = normal_magnitude(solved)
    assert abs(normal_magnitude(out) - mag) < 0.02 * max(mag, 1e-3)
    assert np.array_equal(out, _restore_lowmid(solved, v6, sigma=8.0))
    shifted = _restore_lowmid(np.roll(solved, (19, 31), (0, 1)),
                                  np.roll(v6, (19, 31), (0, 1)))
    assert np.allclose(shifted, np.roll(out, (19, 31), (0, 1)), atol=1e-5)
    assert np.isfinite(_restore_lowmid(solved, np.zeros_like(v6))).all()


def test_chromatic_mineral_relief():
    # Equal luminance matrix/ore isolates colour-only decals from shading.
    y, x = np.mgrid[:256, :256]
    mask = ((x > 70) & (x < 180) & (y > 60) & (y < 190))
    a = np.full((256, 256, 3), 0.3, np.float32)
    a[mask] = [0.10, (0.3 - 0.2126 * 0.10 - 0.0722 * 0.10) / 0.7152, 0.10]
    h = _mineral_height(a, a, np.zeros((256, 256), np.float32))
    assert h[90:160, 100:150].mean() > h[10:40, 10:40].mean() + 0.1
    n = normal_rgb(a, 256, height=h)[..., :3]
    assert np.abs(n[80:170, 68:74, :2].astype(float) - 127.5).max() > 15
    assert np.array_equal(h, _mineral_height(a, a, np.zeros_like(h)))
    shifted = _mineral_height(np.roll(a, (17, 33), (0, 1)),
                                 np.roll(a, (17, 33), (0, 1)), np.zeros_like(h))
    assert np.allclose(shifted, np.roll(h, (17, 33), (0, 1)), atol=1e-5)
    substrate = np.sin(x * 2.0 * np.pi / 8).astype(np.float32)
    face = _mineral_height(a, a, substrate)
    interior = np.s_[85:160, 90:160]
    assert face[interior].std() < 0.5 * substrate[interior].std()

    source = a * (1.0 + 0.2 * np.sin(x * 2.0 * np.pi / 32))[..., None]
    faceted = _mineral_height(source, a, np.zeros_like(h))
    plain = _mineral_height(a, a, np.zeros_like(h))
    assert faceted[interior].std() > plain[interior].std() + 0.01

    flat = np.full_like(a, 0.3)
    assert np.allclose(_mineral_height(flat, flat, np.zeros_like(h)), 0)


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
    h, info = adopt_height("uranium_ore", a, a, np.zeros((256, 256), np.float32),
                              0.22, pinned=True, restore_lowmid=True)
    assert h[:, 20:40].mean() - h[:, 122:126].mean() > 0.1
    n = normal_rgb(a, 256, height=h)[..., :3]
    assert np.abs(n[:, 119:122, 0].astype(float) - 127.5).max() > 10
    assert info["mineral_relief"] and info["lowmid_restored"]
    assert info["recessed_vein"]
    assert 0.0005 < info["magnitude"] < 0.1
    assert np.ptp(h) < 1.0


def test_vein_is_recessed_not_raised():
    """A vein fills a cavity floor; it must not bulge out of the rock."""
    # a flat rock with one equal-value chromatic vein inside it
    a = np.full((256, 256, 3), 0.3, np.float32)
    mask = np.zeros((256, 256), np.float32)
    mask[100:140, 100:140] = 1
    a[mask == 1] = [0.10, 0.30, 0.10]
    h_v6 = np.zeros((256, 256), np.float32)
    raised = _mineral_height(a, a, h_v6, recessed=False)
    recessed = _mineral_height(a, a, h_v6, recessed=True)
    assert raised[mask == 1].mean() > h_v6[mask == 1].mean()
    assert recessed[mask == 1].mean() <= h_v6[mask == 1].mean() + 1e-6


def test_solver_is_consistent_at_production_resolution():
    """solve_height must fit and integrate in the SAME slope convention.

    `normal_of` scales gradients by size/128, but the slope update used raw
    Sobel gradients: at 256 px the light fit saw doubled slopes while the
    update solved for undoubled ones, so the recovered light was wrong even
    though the relight correlation looked good (Astra measured cosine 0.54
    at 256 vs 0.99 at 128).
    """
    from forge.diffusion.channels import _wrap_gauss_np, normal_strength
    from pprlib.core import sobel_wrap
    from forge.diffusion.shading_inversion import fit_shading, relight_corr, solve_height

    S = 256
    yy, xx = np.mgrid[0:S, 0:S].astype(np.float32)
    th = 2 * np.pi / S
    h_true = (0.55 * np.sin(th * (2 * xx + yy))
              + 0.32 * np.sin(th * (3 * xx - 2 * yy) + 0.7)
              + 0.20 * np.sin(th * (5 * xx + 3 * yy) + 1.3)).astype(np.float32)
    light = np.array([0.45, 0.35, 0.82], np.float32)
    light /= np.linalg.norm(light)
    s = normal_strength(S) / 4.0
    gx, gy = sobel_wrap(h_true)
    n = np.stack([-gx * s, -gy * s, np.ones_like(gx)], -1)
    n /= np.linalg.norm(n, axis=-1, keepdims=True) + 1e-8
    shade = 0.18 + 0.82 * np.clip((n * light).sum(-1), 0, 1)
    rho_l = np.full((S, S), 0.55, np.float32)
    I = np.repeat((rho_l * shade)[..., None], 3, -1)
    rho = np.repeat(rho_l[..., None], 3, -1)
    h0 = _wrap_gauss_np(h_true, 4.0)
    h0 = (h0 - h0.mean()) / (h0.std() + 1e-8)
    h = solve_height(I, rho, h0)
    assert relight_corr(h, I, rho) > 0.95
    from forge.diffusion.shading_inversion import normal_of
    fit = fit_shading(I[..., 0], rho[..., 0], n=normal_of(h))
    cos = float(np.dot(fit.light, light))
    assert cos > 0.90, ("recovered light is wrong at 256", cos)
