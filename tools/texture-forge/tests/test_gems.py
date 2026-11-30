from forge.gems import GEM_SET, GEM_SPEC
from functools import lru_cache

import cv2
import numpy as np

from forge.channels.albedo import flatten_tile
from forge.channels import render
from forge.channels.emissive import emissive_data
from forge.channels.height import ADOPTED_V10, PHASE1, adopt_height
from forge.channels.roughness import roughness_data
from forge.color import _chip_scale, hex_mean, retint
from forge.diffusion import GenerationContext, GenerationMode, generate
from forge.diffusion.channels import height_from_albedo
from forge.gems import (
    GEM_CLUSTER_PER, GEM_COVERAGE_MAX, GEM_COVERAGE_TARGET, GEM_SIZE_CLASSES,
    _gem_add_cover, _gem_measure_cover, _gem_rasterise, gem_crystals, gem_embed_apron, gem_paint, gem_relief,
)
from forge.generation import prepare_terrain
from forge.structure import FAMILY_OF, h32, technique_of, vary_structure
from forge.veins import SIGNATURE
from forge.wear import wear_layers

GEMS = sorted(GEM_SET)
COVERAGE_LO, COVERAGE_HI = 0.20, 0.35
AUTHORED_TINT = {
    "crystal": "#9251E5", "diamond": "#DAEEFF", "emerald": "#43CB93", "ruby": "#E33B62",
    "azurite": "#3676D5", "fluorite": "#C6BBEB", "clear_quartz": "#E4E9FA", "sulfur": "#E3C74F",
}


def test_eight_gem_recipes():
    expected = frozenset({
        "crystal", "diamond", "emerald", "ruby",
        "azurite", "fluorite", "clear_quartz", "sulfur",
    })

    assert isinstance(GEM_SET, frozenset)
    assert GEM_SET == expected
    assert GEM_SPEC.keys() == expected


@lru_cache(maxsize=None)
def _build_gem(name):
    """Exercise the faceted recipe over a fresh procedural host instead of an external cache."""
    spec = GEM_SPEC[name]
    source = generate(GenerationContext(name), GenerationMode.procedural)
    tint = spec["host"]
    chips = [tint, *(_chip_scale(tint, factor) for factor in (0.62, 1.30, 0.42))]
    host = wear_layers(retint(vary_structure(source, name), tint, chips, seed_key=name), name)
    crystals, cover = gem_crystals(
        host, name, spec, GEM_SIZE_CLASSES, GEM_COVERAGE_TARGET, GEM_COVERAGE_MAX,
        GEM_CLUSTER_PER, seed=h32("gem" + name),
    )
    painted, _ = gem_paint(host, name, spec, crystals)
    detail, flat = flatten_tile(painted, 256)
    analytic = cv2.resize(height_from_albedo(painted), (256, 256), interpolation=cv2.INTER_AREA)
    solved, _ = adopt_height(name, detail, flat, analytic, 0.235, pinned=True, restore_lowmid=True)
    relief, mask = gem_relief(crystals, solved)
    return dict(crystals=crystals, cover=cover, flat=flat, h=relief, mask=mask)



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
    edge = _gem_rasterise([dict(base, cx=0.0)], size,
                            amp_fn=lambda c: 4.0)
    inner = _gem_rasterise([dict(base, cx=256.0)], size,
                             amp_fn=lambda c: 4.0)
    rolled = np.roll(inner["mask"], 128, axis=1)
    assert np.array_equal(rolled, edge["mask"]), "the mask does not tile"
    assert np.array_equal(np.roll(inner["roof"], 128, axis=1),
                          edge["roof"]), "the roof does not tile"
    assert np.array_equal(np.roll(inner["nrm"], 128, axis=1),
                          edge["nrm"]), "the normals do not tile"


def test_rotated_square_has_all_four_face_sectors():
    size, centre, radius = 512, 256, 30.4
    angles = 0.74 + np.arange(4) * np.pi / 2
    crystal = dict(cx=centre, cy=centre, angs=angles, radii=np.full(4, radius),
                   apex=(0., 0.), table=1., roof=10., ripple=(0.,) * 6, rough=0.,
                   tilt=[(0., 0.)] * 4, tone=1, alt=False)
    y, x = np.mgrid[:size, :size] - centre
    points = np.stack((x, y), axis=-1)
    face_angles = angles + np.pi / 4
    directions = np.stack((np.cos(face_angles), np.sin(face_angles)))
    projection = points @ directions
    expected = projection.max(axis=-1) < radius / np.sqrt(2)
    assert expected.sum() == 1849

    coverage = np.zeros((size, size), dtype=bool)
    _gem_add_cover(coverage, crystal, size)
    assert coverage.sum() == 1849
    np.testing.assert_array_equal(coverage, expected)

    fields = _gem_rasterise([crystal], size)
    np.testing.assert_array_equal(fields["mask"] > 0.5, expected)
    interior = expected & ((x != 0) | (y != 0))
    normal_xy = fields["nrm"][interior, :2]
    normal_xy = normal_xy / np.linalg.norm(normal_xy, axis=-1, keepdims=True)
    np.testing.assert_allclose(normal_xy, directions.T[projection[interior].argmax(axis=-1)], atol=1e-6)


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
    fields = _gem_rasterise(crystals, 512)
    mask = fields["mask"] > 0.5
    # synthetic augmented tile: bright green crystal over dark grey rock
    rock = np.array([0.20, 0.22, 0.20], np.float32)
    gem = np.array([0.05, 0.55, 0.30], np.float32)
    alb = np.where(mask[..., None], gem, rock).astype(np.float32)
    out, own = gem_embed_apron(alb, crystals, seed=7)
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
    out2, own2 = gem_embed_apron(alb, crystals, seed=7)
    assert np.array_equal(out, out2), "the apron is not deterministic"
    assert np.array_equal(own, own2), "ownership is not deterministic"


def test_gem_registry_and_family():
    """The eight gems are minerals in the dark rock, like the five ores."""
    assert set(GEM_SPEC) == set(GEMS)
    assert GEM_SET == set(GEMS)
    for n in GEMS:
        assert FAMILY_OF[n] == "dark_rock", n
        assert technique_of(n) == "shatter", n
        assert SIGNATURE[n]["mode"] == "gem", n
    # the ore veins are untouched
    for n in ["wolframite", "copper_ore", "iron_ore", "uranium_ore", "autunite"]:
        assert SIGNATURE[n]["mode"] == "vein", n
    # the registry counts must not shrink
    assert len(SIGNATURE) == 13
    assert len(PHASE1) == 14
    assert len(ADOPTED_V10) == 22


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
        cov = _gem_measure_cover(t["cover"])
        assert COVERAGE_LO <= cov <= COVERAGE_HI, (name, cov)


def test_quartz_prisms_are_longer_than_compact_diamond_crystals():
    def aspect(crystal):
        angle = crystal["angs"]
        vertices = crystal["radii"] * np.array([np.cos(angle), np.sin(angle)])
        axes = np.linalg.svd(vertices, compute_uv=False)
        return axes[0] / axes[1]

    quartz = [aspect(c) for c in _build_gem("clear_quartz")["crystals"]]
    diamond = [aspect(c) for c in _build_gem("diamond")["crystals"]]
    assert np.median(quartz) > 2.0
    assert np.median(diamond) < 1.25


def test_host_remains_matte_after_authored_roughness_normalization():
    import tomllib
    from pathlib import Path

    material_dir = Path(__file__).resolve().parents[3] / "assets/worldgen/default/materials"
    footprint = np.zeros((8, 8), np.float32)
    footprint[:, :2] = 1.0
    albedo = np.full((8, 8, 3), 0.5, np.float32)
    for stem in ("diamond", "crystal", "clear_quartz"):
        descriptor = material_dir / f"asset-material_{stem}.toml"
        scalar = tomllib.loads(descriptor.read_text())["appearance"]["roughness"]
        green = roughness_data(albedo, scalar, name=stem, mineral_mask=footprint)
        effective = np.clip(scalar * green / green.mean(), 0, 1)
        assert np.median(effective[footprint == 0]) >= 0.70, stem
        assert np.median(effective[footprint == 1]) <= 0.25, stem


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
        fields = _gem_rasterise(one, 256,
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
        game = hex_mean(AUTHORED_TINT[name]) / 255.0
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
    """Gloss and emission belong to the crystal.

    The rock around the crystal stays matte, dark and opaque; the crystal
    is the polished, glowing part.
    """
    for name in GEMS:
        t = _build_gem(name)
        mask = t["mask"]
        assert mask is not None
        inner = mask > 0.9
        rock = mask < 0.05
        rough = roughness_data(
            t["flat"], 0.15,
            name=name, h=t["h"], mineral_mask=mask)
        # the crystal takes the game's declared roughness (clamped so even
        # the dullest gem reads as polished); the rock stays matte
        assert rough[inner].mean() <= 0.56, (name, float(rough[inner].mean()))
        assert rough[rock].mean() > 0.80, (name, float(rough[rock].mean()))
        assert rough[inner].mean() < rough[rock].mean() - 0.30, (
            name, float(rough[inner].mean()), float(rough[rock].mean()))
        # the emission belongs to the crystal, not to the rock
        emis = emissive_data(t["flat"], name, "#000000",
                               mineral_mask=mask)
        if emis is not None:
            em = emis.mean(-1)
            assert em[inner].mean() > 2.0 * em[rock].mean(), (
                name, float(em[inner].mean()), float(em[rock].mean()))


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
    inner, _ = gem_relief([_crystal(256.0)], h)
    # ... which lands two pixels ACROSS THE SEAM when both are rolled
    h_edge = np.roll(h, -128, axis=1)
    edge, _ = gem_relief([_crystal(0.0)], h_edge)
    expected = np.roll(inner, -128, axis=1)
    diff = float(np.abs(edge - expected).max())
    assert diff < 0.5, ("edge seating ignores the ridge across the seam",
                        diff)


def test_apron_ownership_follows_the_pixels():
    """Rock dabs must take channel ownership from the crystal, and gem dabs
    must claim the rock pixels they cover; keying channels on the pre-apron
    mask leaves rock-coloured dabs glossy and emissive."""
    t = _build_gem("emerald")
    crystals = t["crystals"]
    fields = _gem_rasterise(crystals, 512)
    mask = (fields["mask"] > 0.5)
    rock = np.array([0.20, 0.22, 0.20], np.float32)
    gem = np.array([0.05, 0.55, 0.30], np.float32)
    alb = np.where(mask[..., None], gem, rock).astype(np.float32)
    out, own = gem_embed_apron(alb, crystals, seed=9)
    assert own.shape == mask.shape
    assert ((own < 0.5) & mask).sum() > 20, "rock never takes the rim"
    assert ((own > 0.5) & ~mask).sum() > 20, "gem never claims the rock"


def test_gem_channel_ownership_reaches_the_shipped_maps():
    terrain = prepare_terrain(
        GenerationContext("emerald"), GenerationMode.procedural,
        target_hex="#27C768", roughness=0.15, normal_depth=0.235,
    )

    roughness = render("roughness", terrain) / 255
    emissive = render("emissive", terrain) / 255
    assert roughness.mean() > 0.40
    assert emissive.max() > 0.02
    assert roughness[terrain.mineral_mask < 0.05].mean() > 0.80
