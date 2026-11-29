"""Regression tests for the v15 gem model (faceted crystal solids in rock).

The gems used to be a dense carpet of painted shards with no volume. These
tests pin the properties the crystal model exists to deliver: real volume,
a bounded coverage, a gem-tinted rock host, and channels that follow the
crystals rather than the rock.
"""
import os
import sys

import numpy as np
from PIL import Image

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

import ppr_export_stylized as E

GEMS = ["crystal", "diamond", "emerald", "ruby", "azurite", "fluorite",
        "clear_quartz", "sulfur"]

# the coverage band the design holds (measured on the shipped tile)
COVERAGE_LO, COVERAGE_HI = 0.20, 0.35
# the shipped pack's own worst rendered dE between two gems, measured on
# the v14 pack: the new model must not be WORSE
RENDER_D_E_FLOOR = 7.4

_TILES = {}


def _build_gem(name):
    """The gem tile as the exporter builds it, minus the GPU augment.

    Cached: the build is a few seconds per material.
    """
    if name in _TILES:
        return _TILES[name]
    import cv2
    from forge.diffusion.channels import (_seam_blend, height_from_albedo,
                                 normal_depth_target, normal_from_height)
    spec = E.GEM_SPEC[name]
    src, _ = E.family_albedo(E.FAMILY_OF[name], name)
    v = E.vary_structure(src, name)
    chips = [spec["host"],
             E._chip_scale(spec["host"], 0.62),
             E._chip_scale(spec["host"], 1.30),
             E._chip_scale(spec["host"], 0.42)]
    alb = E.retint(v, spec["host"], chips, seed_key=name)
    alb = E.wear_layers(alb, name)
    crystals, _cover = E.gem_crystals(
        alb, name, spec, E.GEM_SIZE_CLASSES, E.GEM_COVERAGE_TARGET,
        E.GEM_COVERAGE_MAX, E.GEM_CLUSTER_PER, seed=E.h32("gem" + name))
    painted, fields = E.gem_paint(alb, name, spec, crystals)
    small = np.asarray(Image.fromarray(
        (np.clip(painted, 0, 1) * 255).astype(np.uint8)).resize(
            (256, 256), Image.LANCZOS)).astype(np.float32) / 255
    I_src = _seam_blend(small, band=3)
    flat = E.flatten_albedo(I_src)
    h_v6 = cv2.resize(height_from_albedo(painted), (256, 256),
                      interpolation=cv2.INTER_AREA)
    anchor = normal_depth_target(
        os.path.join(E.DEFAULT, "textures"), name)
    h_gate, gate = E.adopt_height(name, I_src, flat, h_v6, anchor,
                                  pinned=True, restore_lowmid=True)
    h_out, mask = E.gem_relief(crystals, h_gate)
    _TILES[name] = dict(alb=painted, crystals=crystals, fields=fields,
                        cover=_cover, flat=flat, h=h_out, h_solved=h_gate,
                        mask=mask, gate=gate)
    return _TILES[name]


def test_crystals_tile_across_the_seam():
    """A crystal that straddles the tile edge must CONTINUE across it.

    The rasteriser works in a LOCAL frame and scatters into the tile
    through wrapped indices. Clamping the bounding box to the tile instead
    draws such a crystal on one side only — cut in half — which is what
    stopped the gems tiling.
    """
    size = 256
    base = dict(cy=256.0, angs=np.sort(np.array([0.0, 1.2, 2.4, 3.6, 4.8])),
                radii=np.array([22., 20., 23., 21., 22.]), K=5, tone=1,
                alt=False, roof=20.0, base=0.0, amp=4.0, apex=(0.05, -0.03),
                table=0.7, tilt=[(0.01, -0.02)] * 5,
                ripple=(0.1, 0.1, 0.05, 1., 2., 3.), rough=0.05,
                )
    edge = E._gem_rasterise([dict(base, cx=0.0)], size,
                            amp_fn=lambda c: 4.0)
    inner = E._gem_rasterise([dict(base, cx=256.0)], size,
                             amp_fn=lambda c: 4.0)
    rolled = np.roll(inner["mask"], 128, axis=1)
    assert np.array_equal(rolled, edge["mask"]), "the mask does not tile"
    assert np.array_equal(np.roll(inner["roof"], 128, axis=1),
                          edge["roof"]), "the roof does not tile"
    assert np.array_equal(np.roll(inner["nrm"], 128, axis=1),
                          edge["nrm"]), "the normals do not tile"


def test_crystals_are_not_perfect_geometry():
    """The crystals must not be clean mathematical pyramids.

    A perfectly symmetric pyramid reads as computer geometry. Each crystal
    must carry an offset apex, a per-face tilt and a surface ripple, and
    the class must include the cleaved "table" a real crystal has.
    """
    t = _build_gem("emerald")
    crystals = t["crystals"]
    assert len(crystals) >= 20, len(crystals)
    apex_off = [abs(c["apex"][0]) + abs(c["apex"][1]) for c in crystals]
    assert max(apex_off) > 0.1, "every apex is centred"
    tilts = [max(abs(t[0]) + abs(t[1]) for t in c["tilt"]) for c in crystals]
    assert max(tilts) > 0.03, "no face is tilted"
    tables = [c["table"] for c in crystals]
    assert min(tables) < 0.95, "no crystal is cleaved"
    roughs = [c["rough"] for c in crystals]
    assert max(roughs) > 0.05, "no surface relief"
    # the radii vary, so the outline is chipped rather than a clean polygon
    spreads = [(float(c["radii"].max() - c["radii"].min()) /
                max(float(c["radii"].mean()), 1e-6)) for c in crystals]
    assert max(spreads) > 0.15, "every outline is a regular polygon"


def test_boundary_is_an_apron_not_a_line():
    """The gem/rock boundary must carry OVERLAPPING features.

    The first version terminated every crystal in a clean one-pixel
    polygon edge: contact cues were a 1-px ring and nothing in the scene
    crossed the boundary, so the gems read as decals laid on the rock.

    The merge is applied AFTER the augment (`gem_embed_apron`), because a
    procedural merge painted before the model reads as a colour stain and
    is blended away (measured three times). On a synthetic two-material
    tile this test pins the overlap in BOTH directions: rock-coloured
    dabs inside the crystal's rim, gem-coloured dabs on the adjacent rock.
    """
    t = _build_gem("emerald")
    crystals = t["crystals"]
    fields = E._gem_rasterise(crystals, 512)
    mask = fields["mask"] > 0.5
    # synthetic augmented tile: bright green crystal over dark grey rock
    rock = np.array([0.20, 0.22, 0.20], np.float32)
    gem = np.array([0.05, 0.55, 0.30], np.float32)
    alb = np.where(mask[..., None], gem, rock).astype(np.float32)
    out, own = E.gem_embed_apron(alb, crystals, seed=7)
    diff = np.abs(out - alb).mean(-1)
    inside = mask & (diff > 0.03)
    outside = ~mask & (diff > 0.03)
    assert inside.sum() > 40, ("no rock dabs on the crystal", int(inside.sum()))
    assert outside.sum() > 40, ("no gem dabs on the rock", int(outside.sum()))
    # the dabs are the OPPOSITE material: some pixels inside the rim are
    # essentially rock, and some on the adjacent rock are essentially gem
    rock_d = np.linalg.norm(out[inside] - rock, axis=-1)
    gem_d = np.linalg.norm(out[inside] - gem, axis=-1)
    assert (rock_d < 0.12).sum() > 20, ("no rock-coloured pixels on the "
                                        "crystal", int((rock_d < 0.12).sum()))
    rock_d = np.linalg.norm(out[outside] - rock, axis=-1)
    gem_d = np.linalg.norm(out[outside] - gem, axis=-1)
    assert (gem_d < 0.12).sum() > 20, ("no gem-coloured pixels on the rock",
                                       int((gem_d < 0.12).sum()))
    # and the apron is deterministic
    out2, own2 = E.gem_embed_apron(alb, crystals, seed=7)
    assert np.array_equal(out, out2), "the apron is not deterministic"
    assert np.array_equal(own, own2), "ownership is not deterministic"


def test_gem_registry_and_family():
    """The eight gems are minerals in the dark rock, like the five ores."""
    assert set(E.GEM_SPEC) == set(GEMS)
    assert E.GEM_SET == set(GEMS)
    for n in GEMS:
        assert E.FAMILY_OF[n] == "dark_rock", n
        assert E.technique_of(n) == "shatter", n
        assert E.SIGNATURE[n]["mode"] == "gem", n
    # the ore veins are untouched
    for n in ["wolframite", "copper_ore", "iron_ore", "uranium_ore", "autunite"]:
        assert E.SIGNATURE[n]["mode"] == "vein", n
    # the registry counts must not shrink
    assert len(E.SIGNATURE) == 13
    assert len(E.PHASE1) == 14
    assert len(E.ADOPTED_V10) == 22


def test_gems_have_real_volume():
    """The defect this model exists to fix: the gems had no volume.

    Their height was derived from the albedo, so a flat colour patch gave
    a flat height and the normal map was the rock's noise. The crystals
    are modelled solids: inside the crystal the height must vary, the
    crystal's normal must be markedly stronger than the rock's, and the
    facets must point in several distinct directions.
    """
    from forge.diffusion.channels import normal_from_height
    for name in GEMS:
        t = _build_gem(name)
        mask = t["mask"]
        assert mask.mean() > 0.05, (name, float(mask.mean()))
        inner = mask > 0.9
        # the height varies across the crystal, it is not a flat patch
        assert t["h"][inner].std() > 0.05, (name, float(t["h"][inner].std()))
        n = normal_from_height(t["h"], 8.0)
        mag = np.hypot(n[..., 0], n[..., 1])
        rock = mask < 0.05
        gem = inner
        ratio = float(mag[gem].mean() / max(mag[rock].mean(), 1e-6))
        assert ratio >= 1.35, (name, ratio)
        # the facets must be distinct directions, not one flat plane
        q = np.round(n[gem][:, :2] * 12).astype(int)
        assert len(np.unique(q, axis=0)) >= 3, name


def test_gem_coverage_is_bounded():
    """20-35% of the tile, not the old 54-58% carpet.

    The coverage is measured on the 256 equivalent, because that is the
    shipped tile: the fine crystal class survives the 512->256 halving
    differently from the hero class.
    """
    for name in GEMS:
        t = _build_gem(name)
        cov = E._gem_measure_cover(t["cover"])
        assert COVERAGE_LO <= cov <= COVERAGE_HI, (name, cov)


def test_crystal_size_classes_resolve():
    """All three size classes are present and the hero class resolves.

    A crystal smaller than ~16 px across at 256 cannot show a facet, so
    the hero class is the only one that carries the volume.
    """
    radii = []
    for name in GEMS:
        t = _build_gem(name)
        for c in t["crystals"]:
            radii.append(max(c["radii"]) * 0.5)   # 512 source -> 256
    radii = np.asarray(radii)
    assert len(radii) >= 20, len(radii)
    # the three classes are distinct bands, and all three are populated
    assert (radii > 22).any(), "no hero crystal"
    assert (radii <= 22).any() and (radii > 8).any(), "no medium crystal"
    assert (radii <= 8).any(), "no fine crystal"
    # the hero class clears the resolution floor: >= 16 px across at 256
    assert float(radii.max()) * 2 >= 16, float(radii.max())


def test_crystal_is_faceted_not_a_leaf():
    """A crystal is a solid, not a painted leaf.

    The old shard stamp produced a lens: a smooth, rounded bump. A
    crystal's roof is a PYRAMID, so its height falls off in a straight
    line from the apex to the rim. Measured along a row through one
    isolated crystal's apex, the profile must be linear, not curved.
    """
    checked = 0
    for name in GEMS:
        t = _build_gem(name)
        crystals = t["crystals"]
        # isolate one crystal: the biggest, so the profile has room
        cry = max(crystals, key=lambda c: max(c["radii"]))
        one = [dict(cry, base=0.0, amp=float(cry["roof"]) * 0.5)]
        fields = E._gem_rasterise(one, 256,
                                  amp_fn=lambda c: float(c["amp"]))
        roof = fields["roof"]
        mask = fields["mask"] > 0.9
        ys, xs = np.nonzero(mask)
        if len(ys) < 20:
            continue
        apex = int(np.argmax(roof[ys, xs]))
        cy, cx = int(ys[apex]), int(xs[apex])
        row = roof[cy]
        left = cx
        while left > 0 and mask[cy, left]:
            left -= 1
        prof = row[left + 1:cx + 1]
        if len(prof) < 8:
            continue
        span = float(prof.max() - prof.min())
        if span <= 1e-6:
            continue
        # the crystal's flank is a FLAT face: along the part of the flank
        # between 30% and 80% of the height the profile must be straight.
        # A lens (the old leaf) curves, so it fails this.
        h = prof - prof.min()
        sel = (h > 0.30 * span) & (h < 0.80 * span)
        if sel.sum() < 4:
            continue
        x = np.arange(len(prof), dtype=np.float32)[sel]
        y = h[sel]
        a, b = np.polyfit(x, y, 1)
        resid = float(np.abs(y - (a * x + b)).max())
        assert resid < 0.15 * span, (name, resid, span)
        # and the crystal's faces are FLAT planes: the rasteriser records one
        # true 3D normal per facet, so a crystal must show at most as many
        # distinct normals as it has sides
        nrm = fields["nrm"][mask]
        distinct = len(np.unique(np.round(nrm * 40).astype(int), axis=0))
        assert 3 <= distinct <= int(cry["K"]) + 1, (name, distinct)
        checked += 1
    assert checked >= 1, "no crystal measured"


def test_host_is_gem_tinted_rock():
    """The host is rock carrying a FAINT tint of the gem's hue.

    A neutral host would collapse every gem toward the same grey at
    gameplay distance — the same failure the v14 spec measured for the
    ores (copper<->uranium dE 5.8 against a baseline of 19.2).
    """
    import colorsys
    for name in GEMS:
        t = _build_gem(name)
        flat = t["flat"].reshape(-1, 3)
        # the darkest quartile is the host rock
        lum = flat.mean(1)
        host = flat[lum <= np.percentile(lum, 25)].mean(0)
        game = np.array([int(E.game_swatch(name)[i:i + 2], 16)
                         for i in (1, 3, 5)]) / 255.0
        h, _l, s = colorsys.rgb_to_hls(*host)
        gh, _gl, gs = colorsys.rgb_to_hls(*game)
        dh = abs(h - gh) * 360
        dh = min(dh, 360 - dh)
        # the host's hue IS the gem's hue ...
        assert dh < 12.0, (name, dh)
        # ... but at a fraction of its chroma
        assert s < 0.45, (name, float(s))
        assert s < 0.7 * gs, (name, float(s), float(gs))


def test_channels_follow_the_crystal_mask():
    """Gloss, emission and translucency belong to the crystal.

    The rock around the crystal stays matte, dark and opaque; the crystal
    is the polished, translucent, glowing part.
    """
    for name in GEMS:
        t = _build_gem(name)
        mask = t["mask"]
        assert mask is not None
        inner = mask > 0.9
        rock = mask < 0.05
        rough = E.roughness_data(
            t["flat"], E.parse_rough(os.path.join(
                E.DEFAULT, "materials", f"asset-material_{name}.toml")),
            name=name, h=t["h"], mineral_mask=mask)
        # the crystal takes the game's declared roughness (clamped so even
        # the dullest gem reads as polished); the rock stays matte
        assert rough[inner].mean() <= 0.56, (name, float(rough[inner].mean()))
        assert rough[rock].mean() > 0.80, (name, float(rough[rock].mean()))
        assert rough[inner].mean() < rough[rock].mean() - 0.30, (
            name, float(rough[inner].mean()), float(rough[rock].mean()))
        # the crystal is the only translucent part — but only where the
        # game declares the gem translucent. `azurite` and `sulfur` are
        # `alpha_mode = "opaque"` and must not become translucent.
        trans = E.transmittance_data(t["flat"], name, mineral_mask=mask)
        if E.game_alpha_mode(name) == "blend":
            assert trans[inner].mean() > trans[rock].mean() + 0.15, (
                name, float(trans[inner].mean()), float(trans[rock].mean()))
        else:
            assert trans[inner].mean() < 0.25, (
                name, float(trans[inner].mean()))
        # the emission belongs to the crystal, not to the rock
        emis = E.emissive_data(t["flat"], name, "#000000",
                               mineral_mask=mask)
        if emis is not None:
            em = emis.mean(-1)
            assert em[inner].mean() > 2.0 * em[rock].mean(), (
                name, float(em[inner].mean()), float(em[rock].mean()))


def test_facets_survive_the_flatten():
    """The facet separation must survive into the SHIPPED albedo.

    `flatten_albedo` damps luminance contrast to 40% but preserves
    chromaticity exactly, so a facet difference carried only by
    brightness would be flattened away. The crystals must therefore still
    show chromatic facet separation after the flatten, and the gem's hue
    must dominate over near-white specks.
    """
    from pprlib.quality import srgb_to_lab
    for name in GEMS:
        t = _build_gem(name)
        flat = t["flat"].reshape(-1, 3)
        lum = flat.mean(1)
        sat = flat.max(1) - flat.min(1)
        crystal = flat[(sat > np.percentile(sat, 85)) &
                       (lum > np.percentile(lum, 60))]
        if len(crystal) < 100:
            continue
        lab = srgb_to_lab(crystal * 255.0)
        chroma = np.hypot(lab[:, 1], lab[:, 2])
        # the crystals keep a real chroma, not a washed-out white
        assert float(np.median(chroma)) > 12.0, (
            name, float(np.median(chroma)))
        # and the host stays far below the crystals in chroma
        rock = flat[(sat <= np.percentile(sat, 40))]
        rlab = srgb_to_lab(rock * 255.0)
        rchroma = float(np.median(np.hypot(rlab[:, 1], rlab[:, 2])))
        assert float(np.median(chroma)) > 1.6 * rchroma, (
            name, float(np.median(chroma)), rchroma)


def test_gems_stay_distinguishable_after_the_render_tint():
    """The materials must be distinguishable AFTER the render-time tint.

    `color_rgba` multiplies the tile in the engine, so the separation has
    to be measured on the rendered result. The shipped pack's tightest
    pair is diamond<->clear_quartz at dE 7.4; that is the floor.
    """
    from pprlib.quality import srgb_to_lab
    means = {}
    for name in GEMS:
        t = _build_gem(name)
        game = np.array([int(E.game_swatch(name)[i:i + 2], 16)
                         for i in (1, 3, 5)]) / 255.0
        sw = game * 0.45 + t["flat"].reshape(-1, 3).mean(0) * 0.55
        means[name] = srgb_to_lab(
            E.render(t["flat"], sw).reshape(-1, 3) * 255.0).mean(0)
    worst = 1e9
    worst_pair = None
    for i in range(len(GEMS)):
        for j in range(i + 1, len(GEMS)):
            d = float(np.linalg.norm(means[GEMS[i]] - means[GEMS[j]]))
            if d < worst:
                worst, worst_pair = d, (GEMS[i], GEMS[j])
    assert worst >= RENDER_D_E_FLOOR, (worst_pair, worst)


def test_lab_assets_are_not_registered_in_the_pack():
    """The lighting-lab test assets must not be registered in the pack.

    The engine admits a pack's content sources under an aggregate byte
    limit (102400). The game session's Lighting Lab commit added 13
    descriptors and a 20 KB world file to the manifest, which pushes the
    pack over the limit: the pack then refuses to load at all. The
    exporter does not synthesise the lab assets, so it must not register
    them either.
    """
    import tempfile
    with tempfile.TemporaryDirectory() as directory:
        os.makedirs(os.path.join(directory, "materials"))
        os.makedirs(os.path.join(directory, "textures"))
        os.makedirs(os.path.join(directory, "worlds"))
        manifest = (
            'schema_version = 1\npack_id = "ppr.stylized"\n\n[assets]\n\n'
            '[assets.rock]\nkind = "sim.material"\n'
            'descriptor = "materials/asset-material_basalt.toml"\n\n'
            '[assets.lab_wall]\nkind = "sim.material"\n'
            'descriptor = "materials/asset-material_lab_wall.toml"\n\n'
            '[assets.lab]\nkind = "sim.world"\n'
            'descriptor = "worlds/asset-lighting_lab.toml"\n\n'
            '[assets.lab_white]\nkind = "image.texture"\n'
            'descriptor = "textures/asset-texture_color_textures_lab_white_png.toml"\n'
        )
        open(os.path.join(directory, "pack.toml"), "w").write(manifest)
        for rel in ("materials/asset-material_basalt.toml",
                    "materials/asset-material_lab_wall.toml",
                    "worlds/asset-lighting_lab.toml",
                    "textures/asset-texture_color_textures_lab_white_png.toml"):
            open(os.path.join(directory, rel), "w").write("x = 1\n")
        open(os.path.join(directory, "textures/lab_white.png"), "w").write("x")
        open(os.path.join(directory, "textures/lab_flat_normal.png"), "w").write("x")
        E.drop_lab_assets(directory)
        text = open(os.path.join(directory, "pack.toml")).read()
        assert "lab_" not in text, text
        assert "lighting_lab" not in text, text
        assert "asset-material_basalt.toml" in text, "the real assets went too"
        assert os.path.exists(os.path.join(
            directory, "materials/asset-material_basalt.toml"))
        for rel in ("materials/asset-material_lab_wall.toml",
                    "worlds/asset-lighting_lab.toml",
                    "textures/asset-texture_color_textures_lab_white_png.toml",
                    "textures/lab_white.png",
                    "textures/lab_flat_normal.png"):
            assert not os.path.exists(os.path.join(directory, rel)), rel


def main() -> int:
    test_gem_registry_and_family()
    print("PASS test_gem_registry_and_family")
    test_gems_have_real_volume()
    print("PASS test_gems_have_real_volume")
    test_gem_coverage_is_bounded()
    print("PASS test_gem_coverage_is_bounded")
    test_crystal_size_classes_resolve()
    print("PASS test_crystal_size_classes_resolve")
    test_crystals_tile_across_the_seam()
    print("PASS test_crystals_tile_across_the_seam")
    test_crystals_are_not_perfect_geometry()
    print("PASS test_crystals_are_not_perfect_geometry")
    test_boundary_is_an_apron_not_a_line()
    print("PASS test_boundary_is_an_apron_not_a_line")
    test_crystal_is_faceted_not_a_leaf()
    print("PASS test_crystal_is_faceted_not_a_leaf")
    test_host_is_gem_tinted_rock()
    print("PASS test_host_is_gem_tinted_rock")
    test_channels_follow_the_crystal_mask()
    print("PASS test_channels_follow_the_crystal_mask")
    test_facets_survive_the_flatten()
    print("PASS test_facets_survive_the_flatten")
    test_gems_stay_distinguishable_after_the_render_tint()
    print("PASS test_gems_stay_distinguishable_after_the_render_tint")
    test_lab_assets_are_not_registered_in_the_pack()
    print("PASS test_lab_assets_are_not_registered_in_the_pack")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
