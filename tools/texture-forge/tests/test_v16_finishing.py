"""v16 finishing regressions: periodicity, channel semantics, ownership.

Astra's review (2026-11-13) proved these defects; each test below names the
production change that would make it fail.
"""
import numpy as np

import ppr_export_stylized as E


def _crystal(cx=0.0, cy=128.0):
    return dict(cx=cx, cy=cy, angs=np.sort(np.linspace(0, 2 * np.pi, 6,
                                                       endpoint=False)),
                radii=np.full(6, 20.0, np.float32), K=6, tone=1, alt=False,
                roof=20.0, base=0.0, amp=4.0, apex=(0.05, -0.03), table=0.7,
                tilt=[(0.01, -0.02)] * 6,
                ripple=(0.1, 0.1, 0.05, 1.0, 2.0, 3.0), rough=0.05)


def test_edge_seated_crystal_is_periodic():
    """gem_relief must be translation-equivariant on the torus.

    The seating patch used to be clamped to the tile, so a rock ridge just
    across the SEAM did not raise an edge crystal's seat the way the same
    ridge raises it two pixels away in the interior. That is a seam in the
    FINAL height, which the albedo seam test cannot see. The oracle rolls
    BOTH the height and the crystal, so it tests the neighbourhood
    sampling, not the field.
    """
    S = 256
    rng = np.random.default_rng(3)
    h = (rng.normal(0, 1, (S, S)).astype(np.float32) * 0.02)
    # a rock ridge two pixels from the interior crystal's centre ...
    h[64, 126] = 2.0   # cy=128 in 512-space is row 64 at 256
    inner, _ = E.gem_relief([_crystal(256.0)], h)
    # ... which lands two pixels ACROSS THE SEAM when both are rolled
    h_edge = np.roll(h, -128, axis=1)
    edge, _ = E.gem_relief([_crystal(0.0)], h_edge)
    expected = np.roll(inner, -128, axis=1)
    diff = float(np.abs(edge - expected).max())
    assert diff < 0.5, ("edge seating ignores the ridge across the seam",
                        diff)


def _hill_pit(S=128):
    yy, xx = np.mgrid[-S // 2:S // 2, -S // 2:S // 2].astype(np.float32)
    hill = 2.0 * np.exp(-((xx - 32) ** 2 + (yy - 32) ** 2) / 30.0)
    pit = -2.0 * np.exp(-((xx + 32) ** 2 + (yy + 32) ** 2) / 30.0)
    return hill + pit, (96, 96), (32, 32)   # hill centre, pit centre


def test_cavity_channel_is_bright_in_crevices():
    """`cavity_data` is documented "bright = crevices" but computed
    `blur(h,2) - blur(h,7)`, which is positive on raised features: a
    consumer reading the channel for GI/parallax got the opposite polarity.
    The production change that makes this fail: flipping that difference.
    """
    h, hill_c, pit_c = _hill_pit()
    alb = np.zeros((128, 128, 3), np.float32)
    cav = E.cavity_data(alb, h=h)
    hill, pit = cav[hill_c], cav[pit_c]
    assert cav.min() >= 0.0 and cav.max() <= 1.0
    assert pit > hill + 0.2, ("cavity polarity is inverted", hill, pit)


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
    enc = E.normal_rgba(np.zeros((256, 256, 3), np.float32), 256,
                        h=h, calibrate=False)
    dec = enc[..., :3].astype(np.float32) / 255.0 * 2.0 - 1.0
    got = float(np.hypot(dec[..., 0], dec[..., 1]).mean())
    want = float(np.hypot(*normal_from_height(
        h, normal_strength(256))[..., :2].transpose(2, 0, 1)).mean())
    assert abs(got - want) < 1e-2, (got, want)


def test_manifest_reports_the_shipped_normal():
    """The manifest must record the measured encoded normal, and the decoded
    PNG must agree. Adopted, non-modelled materials must land inside the
    planned 0.60-1.60 band around the default anchor; ores and gems are the
    documented departure (their modelled relief is added after the clamp).
    """
    import json
    import os
    from PIL import Image
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    p = os.path.join(root, "output_stylized", "manifest.json")
    if not os.path.exists(p):
        return
    T = "/home/bek/Projects/ppr/assets/worldgen/stylized/textures"
    if not os.path.isdir(T):
        return
    r = json.load(open(p))
    modelled = set(E.GEM_SET) | set(E.GLOW_METALS)
    bad = []
    for m in r["materials"]:
        sh = m.get("shading") or {}
        if not sh.get("adopted"):
            continue
        anchor = sh.get("normal_anchor")
        mean = sh.get("normal_mean")
        assert anchor and mean, m["material"]
        enc = np.asarray(Image.open(
            os.path.join(T, f"{m['material']}_normal.png")).convert("RGB"),
            np.float32) / 255.0 * 2.0 - 1.0
        decoded = float(np.hypot(enc[..., 0], enc[..., 1]).mean())
        assert abs(decoded - mean) < 0.01, (m["material"], decoded, mean)
        if m["material"] in modelled:
            continue
        if not (0.60 * anchor <= decoded <= 1.60 * anchor):
            bad.append((m["material"], decoded, anchor))
    assert not bad, bad


def test_gem_channel_ownership_reaches_the_shipped_maps():
    """Production wiring check for the ownership mask.

    When `gem_own` was clobbered after the apron, every gem shipped a
    whole-tile glossy roughness (~0.1), a zero emissive map and
    luminance-driven transmission (~0.28). The host must stay matte, the
    crystal emission must exist, and the rock must not transmit.
    """
    import json
    import os
    from PIL import Image
    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    p = os.path.join(root, "output_stylized", "manifest.json")
    T = "/home/bek/Projects/ppr/assets/worldgen/stylized/textures"
    if not (os.path.exists(p) and os.path.isdir(T)):
        return
    r = json.load(open(p))
    for m in r["materials"]:
        name = m["material"]
        if name not in E.GEM_SET:
            continue
        rough = np.asarray(Image.open(
            os.path.join(T, f"{name}_roughness.png")).convert("L"),
            np.float32) / 255.0
        # the rock host dominates the tile: a whole-tile gloss reads ~0.1
        assert rough.mean() > 0.40, (name, float(rough.mean()))
        tr = np.asarray(Image.open(
            os.path.join(T, f"{name}_transmittance.png")).convert("L"),
            np.float32) / 255.0
        assert tr.mean() < 0.20, (name, float(tr.mean()))
        if E.EMISSIVE_CLASS.get(name, 0.0) > 0.0:
            em = np.asarray(Image.open(
                os.path.join(T, f"{name}_emissive.png")).convert("L"),
                np.float32) / 255.0
            assert em.max() > 0.02, (name, "emissive map is empty")


def test_apron_ownership_follows_the_pixels():
    """Rock dabs must take channel ownership from the crystal, and gem dabs
    must claim the rock pixels they cover; keying channels on the pre-apron
    mask leaves rock-coloured dabs glossy and emissive."""
    import tests.test_v15_gem_model as T
    t = T._build_gem("emerald")
    crystals = t["crystals"]
    fields = E._gem_rasterise(crystals, 512)
    mask = (fields["mask"] > 0.5)
    rock = np.array([0.20, 0.22, 0.20], np.float32)
    gem = np.array([0.05, 0.55, 0.30], np.float32)
    alb = np.where(mask[..., None], gem, rock).astype(np.float32)
    out, own = E.gem_embed_apron(alb, crystals, seed=9)
    assert own.shape == mask.shape
    assert ((own < 0.5) & mask).sum() > 20, "rock never takes the rim"
    assert ((own > 0.5) & ~mask).sum() > 20, "gem never claims the rock"


def test_ore_veins_return_the_painted_footprint():
    """The channel writers must use the vein mask that was painted, not a
    saturation threshold that picks up unrelated bright rock."""
    t = E.GEM_SPEC  # any material spec with a palette is irrelevant here
    alb = np.full((128, 128, 3), 0.35, np.float32)
    alb[..., 1] += 0.05 * np.sin(np.linspace(0, 60, 128))[None, :]
    name = "wolframite"
    a1 = E.ore_veins(alb, name, E.ORE_VEIN[name])
    a2, m = E.ore_veins(alb, name, E.ORE_VEIN[name], return_mask=True)
    assert np.array_equal(a1, a2), "return_mask changed the albedo"
    assert m.shape == alb.shape[:2]
    assert m.min() >= 0.0 and m.max() <= 1.0
    assert 0.01 < m.mean() < 0.99, float(m.mean())


def test_gem_host_does_not_transmit():
    """Transmission belongs to the crystal: the rock host must be opaque,
    not 0.30 as the old blend-mode base shipped."""
    from forge.diffusion.channels import _lum
    blend = [n for n in E.GEM_SET if E.game_alpha_mode(n) == "blend"]
    assert blend, "no blend-mode gem to test"
    name = blend[0]
    m = np.zeros((64, 64), np.float32)
    m[:32] = 1.0
    alb = np.full((64, 64, 3), 0.4, np.float32)
    tr = E.transmittance_data(alb, name, mineral_mask=m)
    host = float(tr[40:].mean())
    crystal = float(tr[:30].mean())
    assert host <= 0.08, ("host transmits", host)
    assert crystal >= 0.5, ("crystal does not transmit", crystal)


def test_wetness_is_scaled_per_material_class():
    """A wet film belongs on rock. Ore/metal surfaces are dry and cavern
    volumes are not wet films; the old generator applied one field to all."""
    alb = np.full((128, 128, 3), 0.4, np.float32)
    rng = np.random.default_rng(4)
    alb += rng.normal(0, 0.05, alb.shape).astype(np.float32)
    alb = np.clip(alb, 0, 1)
    h = np.cumsum(rng.normal(0, 1, (128, 128)), axis=0).astype(np.float32)
    rock = E.wetness_data(alb, "basalt", h=h).mean()
    ore = E.wetness_data(alb, "oxygen", h=h).mean()
    assert rock > 0.05, float(rock)
    assert ore < 0.10, float(ore)


def test_augment_score_penalises_grain_and_hue_drift():
    """More high-frequency energy is not automatically better texture."""
    rng = np.random.default_rng(5)
    alb = np.clip(0.4 + rng.normal(0, 0.02, (64, 64, 3)), 0, 1).astype(np.float32)
    fine = rng.normal(0, 0.06, (64, 64, 1)).astype(np.float32)
    grain = np.clip(alb + fine, 0, 1)
    clean = np.clip(alb + fine * 0.15, 0, 1)
    s_grain = E._augment_score(grain, alb)
    s_clean = E._augment_score(clean, alb)
    assert s_clean > 0.5, float(s_clean)
    assert s_grain < s_clean, (float(s_grain), float(s_clean))
    # a hue-rotated candidate of the same detail must lose to the aligned one
    shifted = np.stack([clean[..., 1], clean[..., 2], clean[..., 0]], -1)
    assert E._augment_score(shifted, alb) < E._augment_score(clean, alb)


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
