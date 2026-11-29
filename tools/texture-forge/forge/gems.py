"""Faceted crystal recipes and periodic solid geometry."""

from __future__ import annotations

from typing import Dict, List

import numpy as np
from PIL import Image

from .structure import h32
from .veins import cavity_field


# --------------------------------------------------------------------------
# gem model: faceted crystal solids embedded in the host rock (v15)
# --------------------------------------------------------------------------
# A gem is a mineral in rock, like the v14 vein ores, but a SOLID rather
# than a deposit: each crystal is an irregular polygon base with a pyramid
# roof, rasterised with exact barycentric height and a true 3D face
# normal. The host is the gem's own hue at low chroma on a dark rock, so
# the tile reads as rock carrying that mineral instead of a carpet of
# shards.
#
# host   : the retint target — the gem's hue at saturation 0.18, lightness
#          0.34, derived from the game's declared colour. A neutral host
#          would collapse every gem toward the same grey at gameplay
#          distance.
# palette: dark / mid / bright, all SATURATED. A near-white entry bleaches
#          the tile into confetti, so the third entry is bright but
#          coloured.
# alt    : the second mineral phase, applied to ~20% of the crystals.
GEM_SPEC: Dict[str, dict] = {
    "crystal": dict(host="#554766",
                    palette=("#5B2E9E", "#8F4FE8", "#B583FF"), alt="#B48CFF"),
    "diamond": dict(host="#475866",
                    palette=("#5E7E92", "#9CC4DC", "#C4E2F2"), alt="#C8E4F4"),
    "emerald": dict(host="#476659",
                    palette=("#155F3B", "#25C86A", "#4BFF96"), alt="#4FE0A6"),
    "ruby": dict(host="#66474E",
                 palette=("#8E0E28", "#E82048", "#FF4A70"), alt="#E85070"),
    "azurite": dict(host="#475466",
                    palette=("#17408C", "#3070DC", "#5C9CFF"), alt="#5C93E8"),
    "fluorite": dict(host="#4E4766",
                     palette=("#5B3A9E", "#8F5FE0", "#B58AFF"), alt="#B48CFF"),
    "clear_quartz": dict(host="#474E66",
                         palette=("#6B7488", "#A0AEC4", "#CBD5E4"),
                         alt="#C9D2E2"),
    "sulfur": dict(host="#666047",
                   palette=("#8A6A12", "#E0C03C", "#F7DC6A"), alt="#F0D060"),
}

# the gem material set: the eight materials the crystal model owns
GEM_SET = frozenset(GEM_SPEC)

# three size classes, mixed: the hero class carries the volume, the fine
# class the sparkle. A single size either leaves the facets unreadable (too
# small) or leaves the tile sparse (too large). The radii are at the 512
# source; the hero class is 30-58 px across at the shipped 256, which is
# what it takes for a facet to resolve against the host rock's own cells.
# (label, weight, radius_lo, radius_hi, roof_lo, roof_hi) at the 512 source
GEM_SIZE_CLASSES = (
    ("hero",   0.16, 30.0, 58.0, 20.0, 42.0),
    ("medium", 0.34, 16.0, 30.0, 11.0, 21.0),
    ("fine",   0.50,  8.0, 16.0,  5.0, 11.0),
)
# the coverage band the placement loop holds (measured on the 256
# equivalent, because 20-35% is a property of the shipped tile)
GEM_COVERAGE_TARGET = 0.22
GEM_COVERAGE_MAX = 0.40
GEM_CLUSTER_PER = (2, 4)              # crystals per cluster
GEM_TONE_WEIGHTS = (0.30, 0.50, 0.20)  # dark / mid / bright
GEM_ALT_FRACTION = 0.20               # crystals using the second phase
# roof amplitude per shipped pixel, scaled by the height field's own std,
# so the relief is scale-invariant to the solved field. Tuned by
# measurement: the crystal interior's mean |n.xy| must reach 1.6x the host
# rock's, with under 5% of the interior saturated.
GEM_ROOF_SCALE = 0.85
# world units the crystal's apex must clear the surrounding rock face
GEM_CLEARANCE = 0.30

# the light direction the facet shading is painted against. Any fixed
# direction works — the height field carries the real volume — but it must
# be constant so the pack is deterministic.
GEM_LIGHT = np.array([0.42, 0.58, 0.70], np.float32)
GEM_LIGHT /= float(np.linalg.norm(GEM_LIGHT))

# --------------------------------------------------------------------------
# gem solids: faceted crystals embedded in the host rock (v15)
# --------------------------------------------------------------------------
# A gem is a mineral in rock, like the v14 vein ores, but a SOLID rather
# than a deposit: each crystal is an irregular polygon base with a pyramid
# roof, rasterised with exact barycentric height and a true 3D face
# normal. The host is the gem's own hue at low chroma on a dark rock, so
# the tile reads as rock carrying that mineral instead of a carpet of
# shards.
#
# The crystals are painted into the tile BEFORE the GPU augment, so the
# diffusion model adds its detail over them too: the crystals then carry
# the same micro-detail as the rock they sit in, instead of reading as
# clean procedural polygons pasted onto an authored surface.
#
# Every crystal is rasterised in a LOCAL frame and scattered into the tile
# through wrapped indices, so a crystal that straddles the tile edge
# continues across it. Clamping the bounding box to the tile instead cuts
# such a crystal in half, which is what stopped the gems tiling.

# --------------------------------------------------------------------------
# geometry
# --------------------------------------------------------------------------
def _gem_dilate(mask: np.ndarray, radius: float) -> np.ndarray:
    """A wrap-safe maximum filter (the crystal's boundary feather).

    OpenCV 5 rejects BORDER_WRAP for the morphology filters, so the
    dilation is built from toroidal rolls instead.
    """
    r = int(max(1, round(radius)))
    out = mask.astype(np.float32).copy()
    for dy in range(-r, r + 1):
        for dx in range(-r, r + 1):
            out = np.maximum(out, np.roll(np.roll(mask, dy, 0), dx, 1))
    return out


def _gem_bary(px, py, angs, radii, s):
    """Barycentric coordinates of the apex inside one roof triangle."""
    s2 = (s + 1) % len(angs)
    B = np.array([radii[s] * np.cos(angs[s]),
                  radii[s] * np.sin(angs[s])], np.float32)
    C = np.array([radii[s2] * np.cos(angs[s2]),
                  radii[s2] * np.sin(angs[s2])], np.float32)
    area = float(B[0] * C[1] - B[1] * C[0])
    if abs(area) < 1e-6:
        z = np.zeros(px.shape, np.float32)
        return z, z, z
    bA = ((C[0] - B[0]) * (py - B[1]) - (C[1] - B[1]) * (px - B[0])) / area
    bB = ((-C[0]) * (py - C[1]) - (-C[1]) * (px - C[0])) / area
    bC = (B[0] * py - B[1] * px) / area
    return bA, bB, bC


def _gem_local(cry, size, scale):
    """The crystal's local frame and the wrapped tile indices it maps to.

    The crystal is rasterised in a LOCAL frame (offsets from its centre)
    and scattered into the tile through wrapped indices. Clamping the
    bounding box to the tile instead draws a crystal that straddles the
    edge on one side only — a crystal cut in half, which is exactly what
    stopped the gems tiling.
    """
    r = float(cry["radii"].max()) * scale * 1.15 + 3.0
    n = int(np.ceil(r)) + 2
    d = np.arange(-n, n + 1, dtype=np.float32)
    cx = int(round(cry["cx"] * scale))
    cy = int(round(cry["cy"] * scale))
    xs_abs = (cx + np.arange(-n, n + 1)) % size
    ys_abs = (cy + np.arange(-n, n + 1)) % size
    gx, gy = np.meshgrid(d, d)
    return gx, gy, xs_abs, ys_abs


def _gem_roof_mask(cry, gx, gy, scale):
    """The crystal's footprint and its roof height (normalised, 0..1).

    The outline is CHIPPED: the polygon's radius is modulated by a smooth
    noise in the crystal's local frame, so the silhouette is a broken,
    natural edge rather than a clean polygon. A clean polygon reads as a
    low-poly 3D model, not as a crystal.
    """
    px = gx - cry["apex"][0] * scale
    py = gy - cry["apex"][1] * scale
    angs = cry["angs"]
    radii = cry["radii"] * scale
    th = (np.arctan2(py, px) + 2 * np.pi) % (2 * np.pi)
    sec = np.clip(np.searchsorted(angs, th, side="right") - 1, 0,
                  len(angs) - 1)
    sec2 = (sec + 1) % len(angs)
    # the polygon's radius at this angle (linear between the vertices)
    span = (angs[sec2] - angs[sec]) % (2 * np.pi)
    t = ((th - angs[sec]) % (2 * np.pi)) / np.maximum(span, 1e-6)
    poly_r = radii[sec] + t * (radii[sec2] - radii[sec])
    # The outline is NOT chipped here on purpose: a ragged procedural
    # silhouette reads as ROCK to the diffusion model, which then blends the
    # crystal away. A clean polygon reads as a crystal, and the augment
    # breaks its edges organically.
    inside = np.zeros(px.shape, bool)
    roof = np.zeros(px.shape, np.float32)
    table = max(float(cry["table"]), 1e-3)
    for s in range(len(angs)):
        bA, bB, bC = _gem_bary(px, py, angs, radii, s)
        sel = (bA >= 0) & (bB >= 0) & (bC >= 0) & (sec == s)
        if not sel.any():
            continue
        if not sel.any():
            continue
        inside |= sel
        roof = np.where(sel, np.minimum(bA / table, 1.0), roof)
    return inside, roof


def _gem_surface(cry, gx, gy):
    """A smooth per-crystal surface ripple.

    Perfectly flat faces read as computer geometry. This gives every
    crystal its own gentle relief, as a function of the LOCAL coordinates,
    so the albedo (rasterised at 512) and the height (at 256) agree.
    """
    f = cry["ripple"]
    return (np.sin(gx * f[0] + f[3]) * np.sin(gy * f[1] + f[4])
            + 0.5 * np.sin((gx + gy) * f[2] + f[5]))


def _gem_rasterise(crystals, size, amp_fn=None):
    """Rasterise the crystals into mask / roof / normal / tone fields.

    Each crystal is a pyramid over an irregular polygon: the roof height
    is the exact barycentric interpolation of the apex inside the roof
    triangle, the face normal is that triangle's true 3D normal, and a
    truncated apex gives some crystals the flat "table" a real crystal has.
    Where crystals overlap the taller one wins.
    """
    scale = size / 512.0
    mask = np.zeros((size, size), np.float32)
    roof = np.zeros((size, size), np.float32)
    nrm = np.zeros((size, size, 3), np.float32)
    tone = np.zeros((size, size), np.float32)
    altm = np.zeros((size, size), np.float32)
    for cry in crystals:
        gx, gy, xs_abs, ys_abs = _gem_local(cry, size, scale)
        amp = float(amp_fn(cry)) if amp_fn else float(cry["roof"] * scale)
        if amp <= 0.0:
            continue
        inside, prof = _gem_roof_mask(cry, gx, gy, scale)
        if not inside.any():
            continue
        hp = amp * prof + _gem_surface(cry, gx, gy) * cry["rough"] * scale
        hp = np.where(inside, hp, -1e9)
        # the per-face normal
        px = gx - cry["apex"][0] * scale
        py = gy - cry["apex"][1] * scale
        angs = cry["angs"]
        radii = cry["radii"] * scale
        th = (np.arctan2(py, px) + 2 * np.pi) % (2 * np.pi)
        sec = np.clip(np.searchsorted(angs, th, side="right") - 1, 0,
                      len(angs) - 1)
        lnrm = np.zeros(px.shape + (3,), np.float32)
        for s in range(len(angs)):
            sel = (sec == s) & inside
            if not sel.any():
                continue
            s2 = (s + 1) % len(angs)
            B = np.array([radii[s] * np.cos(angs[s]),
                          radii[s] * np.sin(angs[s])], np.float32)
            C = np.array([radii[s2] * np.cos(angs[s2]),
                          radii[s2] * np.sin(angs[s2])], np.float32)
            n = np.cross(np.array([B[0], B[1], -amp], np.float32),
                         np.array([C[0], C[1], -amp], np.float32))
            n = n / max(float(np.linalg.norm(n)), 1e-6)
            if n[2] < 0:
                n = -n
            # each face is tilted a little, so no two faces are parallel
            t = cry["tilt"][s]
            n = np.array([n[0] + t[0], n[1] + t[1], n[2]], np.float32)
            n = n / max(float(np.linalg.norm(n)), 1e-6)
            lnrm[sel] = n
        idx = np.ix_(ys_abs, xs_abs)
        cur_roof = roof[idx]
        take = inside & (hp > cur_roof)
        roof[idx] = np.where(take, hp, cur_roof)
        mask[idx] = np.where(take, 1.0, mask[idx])
        nrm[idx] = np.where(take[..., None], lnrm, nrm[idx])
        tone[idx] = np.where(take, float(cry["tone"]), tone[idx])
        altm[idx] = np.where(take, 1.0 if cry["alt"] else 0.0, altm[idx])
    return {"mask": mask, "roof": roof, "nrm": nrm, "tone": tone,
            "alt": altm}


def _gem_measure_cover(cover):
    """A coverage mask's value on its 256 equivalent.

    20-35% is a property of the SHIPPED tile: the fine crystal class
    survives the 512->256 halving differently from the hero class, so a
    measurement taken at 512 is not a measurement of the shipped tile.
    """
    small = np.asarray(Image.fromarray(
        (cover.astype(np.float32) * 255).astype(np.uint8)).resize(
            (256, 256), Image.LANCZOS)).astype(np.float32) / 255
    return float(small.mean())


def _gem_add_cover(cover, cry, size):
    """Accumulate one crystal's footprint into the coverage mask."""
    scale = size / 512.0
    gx, gy, xs_abs, ys_abs = _gem_local(cry, size, scale)
    inside, _ = _gem_roof_mask(cry, gx, gy, scale)
    if not inside.any():
        return
    cover[np.ix_(ys_abs, xs_abs)] |= inside


# --------------------------------------------------------------------------
# placement
# --------------------------------------------------------------------------
def gem_crystals(alb, name, spec, size_classes, coverage_target,
                 coverage_max, cluster_per, seed="gem"):
    """The seeded list of crystal solids for one gem.

    Clusters of crystals whose centres are biased toward the host rock's
    crevice network, in three size classes. The list is built once and
    used both for the albedo painting and for the height relief, so the
    two agree on where the crystals are.
    """
    S = alb.shape[0]
    from forge.diffusion.channels import _wrap_gauss_np
    rng = np.random.default_rng(seed)
    cav = cavity_field(alb)
    cavw = np.clip(_wrap_gauss_np(cav, S * 0.010) * 1.8, 0, 1)
    tonef = _wrap_gauss_np(rng.random((S, S)).astype(np.float32), S * 0.020)
    tonef = (tonef - tonef.min()) / max(float(tonef.max() - tonef.min()), 1e-6)
    altf = _wrap_gauss_np(rng.random((S, S)).astype(np.float32), S * 0.030)
    altf = (altf - altf.min()) / max(float(altf.max() - altf.min()), 1e-6)
    cls_w = np.array([c[1] for c in size_classes], np.float64)
    cls_cum = np.cumsum(cls_w / cls_w.sum())

    crystals = []
    cover = np.zeros((S, S), bool)
    guard = 0
    relax = 0.0
    while True:
        guard += 1
        if guard > 4000:
            if relax < 0.7:
                relax = min(0.7, relax + 0.2)
                guard = 0
                continue
            break
        cx = float(rng.uniform(0, S))
        cy = float(rng.uniform(0, S))
        bias = 0.30 + 0.70 * float(cavw[int(cy) % S, int(cx) % S]) + relax
        if rng.random() > min(bias, 1.0):
            continue
        u = float(rng.random())
        k = int(np.searchsorted(cls_cum, u))
        k = min(k, len(size_classes) - 1)
        _lab, _w, r_lo, r_hi, roof_lo, roof_hi = size_classes[k]
        spread = float(rng.uniform(r_lo, r_hi)) * 0.45
        for _ in range(int(rng.integers(cluster_per[0], cluster_per[1] + 1))):
            jx = cx + rng.uniform(-spread, spread)
            jy = cy + rng.uniform(-spread, spread)
            r = float(rng.uniform(r_lo, r_hi))
            sides = int(rng.integers(4, 9))
            angs = np.sort(rng.uniform(0, 2 * np.pi, sides))
            # a notched silhouette: the radii vary a lot, so the outline is
            # chipped rather than a clean polygon
            radii = r * rng.uniform(0.80, 1.20, sides)
            tw = float(tonef[int(jy) % S, int(jx) % S])
            ti = int(np.searchsorted(np.cumsum((0.30, 0.50, 0.20)), tw))
            ti = min(ti, 2)
            _cry = {
                "cx": float(jx % S), "cy": float(jy % S),
                "angs": angs, "radii": radii, "K": sides, "tone": ti,
                "alt": bool(altf[int(jy) % S, int(jx) % S] > 0.80),
                "roof": float(rng.uniform(roof_lo, roof_hi)),
                # an offset apex: the faces are not symmetric
                "apex": (float(rng.uniform(-0.12, 0.12)),
                         float(rng.uniform(-0.12, 0.12))),
                # a cleaved table on some crystals, a point on others
                "table": float(rng.uniform(0.72, 1.0)
                               if rng.random() < 0.30 else 1.0),
                # each face is tilted a little
                "tilt": [(float(rng.uniform(-0.05, 0.05)),
                          float(rng.uniform(-0.05, 0.05)))
                         for _ in range(sides)],
                # the gentle surface ripple
                "ripple": (float(rng.uniform(0.05, 0.16)),
                           float(rng.uniform(0.05, 0.16)),
                           float(rng.uniform(0.03, 0.10)),
                           float(rng.uniform(0, 6.3)),
                           float(rng.uniform(0, 6.3)),
                           float(rng.uniform(0, 6.3))),
                "rough": float(rng.uniform(0.03, 0.11)),
            }
            crystals.append(_cry)
            _gem_add_cover(cover, _cry, S)
        # measured after every CLUSTER (one placement iteration): the hero
        # crystals are large, so a coarser check overshoots the band
        # (measured: eight hero crystals can add 15 percentage points)
        reach = _gem_measure_cover(cover)
        if reach >= coverage_target or reach >= coverage_max:
            break
    return crystals, cover


# --------------------------------------------------------------------------
# painting and relief
# --------------------------------------------------------------------------
def gem_paint(alb, name, spec, crystals, fields=None, light=None):
    """Paint the crystals' facets into the host rock.

    Each facet takes its colour from the gem's palette, shifted
    CHROMATICALLY toward the brighter entry where the facet faces the light
    and toward the darker entry where it faces away. The shift must be
    chromatic and not only a brightness change: `flatten_albedo` damps
    luminance contrast to 40% but preserves chromaticity exactly, so a
    facet difference carried only by brightness would be flattened away in
    the shipped tile.

    The crystal also picks up the rock: its lower faces carry the host's
    dust and its rim is weathered, so it reads as a mineral IN the rock
    rather than a shape laid on top of it.
    """
    S = alb.shape[0]
    from forge.diffusion.channels import _wrap_gauss_np
    if fields is None:
        fields = _gem_rasterise(crystals, S)
    mask = fields["mask"]
    nrm = fields["nrm"]
    tone = fields["tone"]
    altm = fields["alt"]
    roof = fields["roof"]
    if light is None:
        light = GEM_LIGHT

    pal = np.array([[int(h[i:i + 2], 16) for i in (1, 3, 5)]
                    for h in spec["palette"]], np.float32) / 255.0
    alt_col = np.array([int(spec["alt"][i:i + 2], 16) for i in (1, 3, 5)],
                       np.float32) / 255.0

    lit = np.clip(nrm @ light, -1.0, 1.0)
    base = pal[np.clip(tone.astype(int), 0, len(pal) - 1)]
    dark = pal[0][None, None, :]
    bright = pal[2][None, None, :]
    mid = np.where(altm[..., None] > 0.5, alt_col[None, None, :], base)
    # the shift spans a FULL palette step, so the facets separate strongly
    # and chromatically: a shadowed facet goes to the darker entry, a lit
    # one to the brighter entry
    lower = np.where(tone[..., None] < 0.5, dark * 0.80, dark)
    upper = np.where(tone[..., None] > 0.5, bright,
                     np.where(tone[..., None] < 0.5, mid, bright * 1.10))
    w = np.clip((lit + 0.10) / 0.55, 0.0, 1.0)[..., None]
    col = lower * (1 - w) + upper * w
    col = np.clip(col * (0.86 + 0.28 * (lit + 1.0) * 0.5)[..., None], 0, 1)
    # the glint: a tight specular highlight on the faces that point at the
    # light. It is the cue that reads as "crystal" rather than as a flat
    # polygon, and it survives the flatten because it is chromatic.
    glint = np.clip(lit, 0, 1) ** 26
    col = np.clip(col + glint[..., None] * 0.55, 0, 1)
    # a crystal edge: where the facet normal changes, a bright rim
    gx = np.abs(np.roll(nrm[..., 0], 1, 1) - nrm[..., 0])
    gy = np.abs(np.roll(nrm[..., 1], 1, 0) - nrm[..., 1])
    edge = np.clip((gx + gy) * 3.0, 0, 1) * mask
    col = np.clip(col + edge[..., None] * 0.18, 0, 1)
    # the rock's dust settles on the crystal's lower faces, and its rim is
    # weathered: the crystal is not a clean shape laid on the rock
    peak = max(float(roof.max()), 1e-6)
    low = np.clip(1.0 - roof / peak, 0, 1)[..., None]
    host = alb.reshape(-1, 3).mean(0)[None, None, :]
    col = col * (1.0 - 0.45 * low) + host * (0.45 * low)
    # The composite alpha stays BINARY and there is deliberately NO tint
    # halo and NO feather: measured on the shipped pack, softening the
    # boundary (or chipping the outline) reads as a colour STAIN to the
    # diffusion model, which then blends the crystal away. The model keys
    # on the crisp boundary contrast to keep the crystal an object; the
    # boundary is merged AFTER the augment, on the augmented tile's own
    # pixels (see gem_embed_apron).
    k = (mask * 0.97)[..., None]
    out = np.clip(alb * (1.0 - k) + col * k, 0, 1)
    out = np.clip(_wrap_gauss_np(out, 0.45) * 0.3 + out * 0.7, 0, 1)
    return out.astype(np.float32), fields


def gem_relief(crystals, h_solved, fields=None, size=None):
    """The crystals' height contribution at the shipped size.

    The crystal is a plug set into the rock: its base is the rock face
    under it and its roof rises from there to the apex. The roof is raised
    per crystal until the apex clears the surrounding rock face, so a
    crystal in a deep crevice is taller rather than buried.

    Inside the footprint the crystal REPLACES the solved height — the solve
    fits itself to the painted facets, so adding on top would double-count
    the geometry — but the ROCK still wins wherever it is higher than the
    crystal. That is what sets the crystal into the rock: the rock's relief
    interrupts the crystal's lower faces instead of the crystal floating on
    top of a flat slab.
    """
    size = size or h_solved.shape[0]
    std_h = float(h_solved.std())

    def seat(cry):
        cx = int(cry["cx"] * size / 512.0) % size
        cy = int(cry["cy"] * size / 512.0) % size
        r = int(max(cry["radii"]) * size / 512.0) + 3
        # the seating neighbourhood must WRAP like the rasteriser: clamping
        # the patch at the tile edge gave an edge crystal a different roof
        # amplitude than the same crystal in the interior (measured: a
        # 10.99 final-height difference between the two).
        d = np.arange(-r, r + 1)
        ys = (cy + d) % size
        xs = (cx + d) % size
        patch = h_solved[np.ix_(ys, xs)]
        base = float(h_solved[cy, cx])
        rim = float(patch.max())
        roof_px = cry["roof"] * 0.5        # the 512 source -> 256 shipped
        amp = GEM_ROOF_SCALE * roof_px * std_h
        amp = max(amp, (rim - base) * 1.2 + GEM_CLEARANCE)
        return base, amp

    for cry in crystals:
        base, amp = seat(cry)
        cry["base"] = base
        cry["amp"] = amp

    fields = _gem_rasterise(crystals, size,
                             amp_fn=lambda c: float(c["amp"]))
    mask = fields["mask"]
    # the crystal's own surface: its base plus the roof
    crystal_h = _gem_base_field(crystals, size) + fields["roof"]
    # the rock wins wherever it is higher: the crystal is set INTO it
    out = np.where(mask > 0.5, np.maximum(h_solved, crystal_h), h_solved)
    # the contact groove: a dip in the ROCK around the crystal, so the
    # height field embeds it too. (Subtracting it from crystal_h was dead
    # code — crystal_h is only used inside the mask, and the groove ring
    # lives outside it.)
    rim = np.clip(_gem_dilate(mask, 2.0) - mask, 0, 1)
    out = np.where(mask > 0.5, out, out - rim * (GEM_ROOF_SCALE * 1.6 * std_h))
    return out.astype(np.float32), mask


def gem_embed_apron(alb: np.ndarray, crystals: List[dict], seed: int,
                    size: int = None) -> np.ndarray:
    """Merge the crystals into the AUGMENTED rock (applied after the GPU).

    Procedural merge features painted BEFORE the augment do not survive:
    the diffusion model keeps a crystal only while its boundary contrast is
    crisp, and any procedural softening — a feathered alpha, a tint halo, a
    rock chip biting the silhouette — is read as a colour stain and blended
    away (measured three times). The vein ores hit the same wall and solved
    it the same way: their relief is applied AFTER the augment, so the model
    never sees it.

    So the embedding is applied here, on the augmented tile, using that
    tile's OWN pixels: rock-coloured dabs sampled from just outside the
    crystal are stamped over its outer rim, gem-coloured dabs sampled from
    inside are stamped onto the adjacent rock, and the contact is darkened
    by the rock's own texture contrast. Both sides of the boundary then
    carry the model's detail, which is what merges them.

    Wrap-safe and deterministic: every index is taken modulo the tile, and
    the placement is seeded.
    """
    S = size or alb.shape[0]
    from forge.diffusion.channels import _wrap_gauss_np
    fields = _gem_rasterise(crystals, S)
    mask = (fields["mask"] > 0.5).astype(np.float32)
    own = mask.copy()
    rk = 1.0 - mask
    # local colours, both measured on the AUGMENTED tile
    gw = _wrap_gauss_np(mask, 5.0)
    gem_col = _wrap_gauss_np(alb * mask[..., None], 5.0) / \
        np.maximum(gw, 1e-3)[..., None]
    rw = _wrap_gauss_np(rk, 5.0)
    rock_col = _wrap_gauss_np(alb * rk[..., None], 5.0) / \
        np.maximum(rw, 1e-3)[..., None]
    out = alb.copy()
    # the contact crevice: a narrow dark ring just outside the rim,
    # modulated by the rock's own texture contrast, so it reads as the
    # rock's crevice and not as a drawn outline
    rim = np.clip(_gem_dilate(mask, 2.0) - mask, 0, 1)
    detail = np.clip(np.abs(alb - rock_col).mean(-1) * 4.0, 0.0, 1.0)
    out = np.clip(out * (1.0 - (0.30 * rim * (0.35 + 0.65 * detail))[..., None]),
                  0, 1)
    # dabs: rock ON the crystal rim, gem ON the adjacent rock. Each is a
    # soft-edged disc of the LOCAL colour from the augmented tile, stamped
    # with a radial alpha so it settles in rather than reading as paint.
    rng = np.random.default_rng(seed)
    pts = np.argwhere(rim > 0.5)
    if len(pts):
        def stamp(cy, cx, r, col, own_value):
            yy, xx = np.mgrid[-r:r + 1, -r:r + 1]
            d = np.hypot(yy, xx) / max(r, 1)
            # a flat-topped profile: the dab is mostly its own colour, so
            # the rock side of the boundary carries real rock pixels, and
            # only its outer edge fades
            a = np.clip((1.20 - d) / 0.60, 0.0, 1.0) * 0.90
            sel = a > 0.02
            ys = (cy + yy[sel]) % S
            xs = (cx + xx[sel]) % S
            aa = a[sel][:, None]
            jit = 0.88 + 0.24 * rng.random((sel.sum(), 1)).astype(np.float32)
            dab = np.clip(col[None, :] * jit, 0, 1)
            out[ys, xs] = np.clip(out[ys, xs] * (1 - aa) + dab * aa, 0, 1)
            # constituent ownership follows the pixels, BLENDED by the
            # dab's own alpha: a soft dab moves ownership partway and a
            # solid dab takes it, so the channel writers (gloss, emission,
            # transmission) agree with the colour instead of keying on the
            # pre-apron crystal mask
            a1 = aa[:, 0]
            own[ys, xs] = own[ys, xs] * (1.0 - a1) + own_value * a1

        n_rock = min(len(pts), max(24, int(len(crystals) * 3)))
        for _ in range(n_rock):
            i = int(rng.integers(0, len(pts)))
            cy, cx = int(pts[i, 0]), int(pts[i, 1])
            stamp(cy, cx, int(rng.integers(1, 4)), rock_col[cy, cx], 0.0)
        n_gem = min(len(pts), max(16, int(len(crystals) * 2)))
        for _ in range(n_gem):
            i = int(rng.integers(0, len(pts)))
            cy, cx = int(pts[i, 0]), int(pts[i, 1])
            # step outward, away from the crystal, so the gem spills INTO rock
            sy = (cy + int(rng.integers(-3, 4))) % S
            sx = (cx + int(rng.integers(-3, 4))) % S
            stamp(sy, sx, int(rng.integers(1, 3)), gem_col[cy, cx], 1.0)
    return np.clip(out, 0, 1).astype(np.float32), own


def _gem_base_field(crystals, size):
    """The rock face each crystal is seated on, gathered into the tile."""
    base = np.zeros((size, size), np.float32)
    scale = size / 512.0
    for cry in crystals:
        gx, gy, xs_abs, ys_abs = _gem_local(cry, size, scale)
        inside, _ = _gem_roof_mask(cry, gx, gy, scale)
        if not inside.any():
            continue
        idx = np.ix_(ys_abs, xs_abs)
        base[idx] = np.where(inside, float(cry.get("base", 0.0)),
                              base[idx])
    return base
