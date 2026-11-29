# Gem model rework — faceted crystal solids embedded in rock (v15)

**Date:** 2026-11-12
**Status:** design approved — option 1 (faceted solids, proud); gems in mixed
size classes covering 20–35% of the tile; host derived from the gem colour at
low chroma. Reviewed by an independent builder check; every open question
from that check is settled below with a measurement.
**Scope:** `ppr_export_stylized.py`, `qa_preview.py`, tests, `CHANGES_PPR.md`

> **Supersedes part of v14.** The v14 spec's `SIGNATURE` `mode="crystal"`
> entries (the eight gems) are replaced by `mode="gem"`. The five vein ores
> are untouched by this document.

## Intent

The gems — `crystal`, `diamond`, `emerald`, `ruby`, `azurite`, `fluorite`,
`clear_quartz`, `sulfur` — currently read as a **dense carpet of angular
shards** covering 54–58% of every tile. There is no host rock visible at
all: `retint` maps the *entire* tile onto the gem's hue, and
`signature_overlay` then stamps more of the same hue on top of it. The
result is a monochrome field of broken glass.

The goal, set by the user's reference image: **gems spread embedded in the
rocks** — small bright crystal clusters scattered across a dark rock host,
each cluster a set of real crystals with real volume.

## Why the current model fails

Two independent defects.

### Defect 1 — there is no host

`export_material` (`ppr_export_stylized.py:1796-1802`) sets the retint
target to the game's own swatch for every non-vein material. For a gem
that means the anchor's rock *and* its crystal chunks are both pushed onto
the gem's hue. `signature_overlay` then stamps ~55% more coverage of the
same palette. Measured on the shipped `crystal` tile: mean RGB
`(0.545, 0.320, 0.808)`, saturation p50 0.63 / p90 0.72 — one hue across the
whole frame, no host.

### Defect 2 — the gems have no volume

The shipped height field is *derived from the albedo*
(`height_from_albedo` → `h_v6` → `adopt_height`), and `_mineral_height`
only raises the **chroma footprint** — a colour region, not a solid. A flat
colour patch therefore yields a flat height, and the normal map is just the
rock's micro-noise.

Measured on the shipped `crystal` tile: the normal map is a uniform field
of high-frequency "shattered glass" with no readable crystal form anywhere
in the frame — the same defect the v14 rework diagnosed for the ores'
leaves, one level up.

This is why the gems must become **modelled solids**, not colour regions.

## The model

A gem becomes a mineral in rock, exactly like the v14 vein ores — but a
*solid* rather than a deposit.

### 1. Host: a dark rock carrying a faint tint of the gem colour

The gems join the ores' host: the `dark_rock` family anchor, the `shatter`
technique, and a retint target that is the gem's own hue at low chroma.

| | before | after |
|---|---|---|
| `FAMILY_OF` | `crystal` (7 gems), `halite` (sulfur) | `dark_rock` (all 8) |
| `TECHNIQUE` | `facet` (7), `pebble` (sulfur) | `shatter` (all 8) |
| retint target | the game's own swatch | `GEM_SPEC[name]["host"]` |

**The host is derived, not hand-picked.** Each host is the gem's game colour
converted to HLS and rebuilt at **saturation 0.18, lightness 0.34** — the
gem's hue, faintly, on a dark rock. This is systematic, so a ninth gem
would be handled by the same rule, and it is what makes the render gate
below pass.

Derived values (stored in `GEM_SPEC` so the pack is reproducible):

| gem | host | gem | host |
|---|---|---|---|
| crystal | `#554766` | diamond | `#475866` |
| emerald | `#476659` | ruby | `#66474E` |
| azurite | `#475466` | fluorite | `#4E4766` |
| clear_quartz | `#474E66` | sulfur | `#666047` |

The shipped swatch keeps the **game's** colour as its 45% term
(`export_material:1867` already mixes `game_hex` with the tile mean), so the
material still reads as "emerald" in game even though the texture's host is
a faint emerald-tinted grey. This mirrors the v14 vein-ore contract, and the
swatch formula is **not** changed.

### 2. Geometry: a faceted crystal solid

A new primitive replaces the shard stamp for gems.

Each crystal is a **faceted solid**: an irregular polygon base with a
pyramid roof rising to an apex.

- base: `K = 4…8` sides, per-vertex radius jitter (0.80–1.20×)
- roof: apex at the base centre, **offset** from it, so the faces are not
  symmetric
- height at a pixel: exact barycentric interpolation inside the triangle
  `(apex, v_k, v_{k+1})` — no approximation
- face normal: the true 3D normal of that triangle, each face **tilted** a
  little, so no two faces are parallel
- the apex may be **truncated** into a flat "table", the way a real
  crystal is cleaved
- a gentle **surface ripple** and a **chipped outline** (the polygon's
  radius modulated by a noise in the crystal's local frame)

**Size is a hard requirement, not a taste call.** The tile ships at 256².
A facet must be at least ~4 px to read as a facet in the normal map, so a
crystal must be ≥ ~16 px across at 256².

But a single size is not the answer either: one size large enough to
resolve leaves the tile sparse and reads as scattered gravel, and one size
small enough to scatter reads as confetti with no readable crystal. The
gems therefore come in **three size classes**, mixed:

| class | weight | radius at 512 | across at 256² | reads as |
|---|---|---|---|---|
| hero | 16% | 30–58 px | 30–58 px | a readable faceted crystal |
| medium | 34% | 16–30 px | 16–30 px | a small cluster of crystals |
| fine | 50% | 8–16 px | 8–16 px | bright mineral specks in the rock |

The hero class carries the volume; the fine class carries the sparkle. A
prototype at a single size ("few large", ≈5% coverage) left the facets
readable but the tile looked like scattered gravel; at 20–35% coverage with
a single small size it read as confetti. The mixture is what produces
"small bright gem clusters scattered across dark rock".

**The hero class had to grow during implementation.** At the first cut
(17–30 px across at 256²) the crystals were the same scale as the host
rock's own cells — the `dark_rock` anchor is a bed of ~30 px chunks — so
the crystal facets were lost in the rock's relief: measured, the crystal
region's mean |n.xy| was only 1.43× the rock's, and the normal map showed
no readable crystal at all. Growing the hero class to 30–58 px across and
raising the roof scale (below) brought the ratio to 1.60 with the crystal
forms clearly readable.

### 2a. The crystals must tile

**This was a bug, found by the user, and its root cause is worth
recording.** The first implementation rasterised each crystal inside a
bounding box clamped to the tile. A crystal straddling the tile edge was
therefore drawn on **one side only** — cut in half — so the gems did not
tile: every edge showed a crystal sliced in two.

The fix is to rasterise in a **local frame** (offsets from the crystal's
centre) and scatter the result into the tile through **wrapped indices**.
Verified: a crystal centred on the tile edge is now *bit-identical* to the
same crystal placed inside the tile and rolled onto the edge — mask, roof
and normals all match exactly.

The same wrapping applies to the coverage mask and to the crystal's base
field, so the geometry, the coverage measurement and the relief all agree.

### 2b. The crystals must profit from the GPU

The crystals are painted into the tile **before** the GPU augment, so the
diffusion model adds its detail over them as well as over the rock. This
is the single biggest visual change in the model: a procedurally painted
crystal is a flat colour field with razor-sharp geometric edges, and the
diffusion breaks both — the crystals end up carrying the same micro-detail
as the rock they sit in, with soft, organic edges.

Two consequences:

- the augment's **prompt** for the gems names the gem's own saturated
  colour ("dark rock bed with bright faceted crystal clusters embedded in
  it, green palette, …") rather than the dark host tint, or the model
  pulls the crystals toward the rock;
- the augment's **cache key** must be invalidated, because the gems'
  pre-augment tile changed (`HOST_REVISION`).

The vein ores keep their relief *after* the augment — the augment must
never see the vein — so the two models deliberately differ in ordering.

### 2c. The crystals must be embedded in the rock

A crystal painted on a rock reads as a decal, whatever its geometry. The
cues that set a crystal into the rock:

- **the rock wins.** Inside the crystal's footprint the height is the
  maximum of the rock's and the crystal's, so the rock's own relief
  interrupts the crystal's lower faces instead of the crystal floating on
  a flat slab;
- **a contact groove** in the height at the crystal's boundary, and the
  matching **contact shadow** in the albedo;
- **the rock shows through** the crystal's very rim, so the crystal
  emerges from the rock rather than being a shape laid on it;
- **the rock's dust** settles on the crystal's lower faces, where the
  roof is low.

### 2d. The silhouette must NOT be chipped

A procedural chipping noise on the crystal's outline — a natural-looking
idea — **made the crystals disappear**. Measured: with the chipped
outline the shipped gems showed only faint coloured patches, because a
ragged procedural silhouette reads as ROCK to the diffusion model, which
then blends the crystal away.

The outline is therefore left clean, and the augment breaks its edges
organically. This is the clearest lesson of the whole change: the
diffusion model is not a post-process on top of the procedural art, it is
part of how the shape is read, and the procedural shape has to be
legible to it.

### 2e. The boundary must be an apron of overlapping objects — not a gradient

The user's third review: "the border between gems and rocks does not feel
natural — there is no embedding, no overlapping features to merge the 2."
The diagnosis was structural: the contact cues were all a **1-px ring**
(`dilate(mask,1) - mask`), nothing in the scene crossed the boundary, and
the contact groove in the height was **dead code** — it was subtracted
from `crystal_h`, which is only ever read *inside* the mask, while the
groove ring lives *outside* it. Even the height field had no embedding.

**The fix had to move after the augment, and that is the main lesson.**
Four pre-augment merge treatments were implemented and measured on the
shipped pack: a feathered composite alpha, a gem-tint halo decaying into
the rock, gem splinters straddling the crystal rims, and rock chips
biting into the silhouettes. Every one of them reduced the crisp boundary
contrast, and the diffusion model read the crystals as colour stains and
blended them away — the gems shipped washed out, with no crystal forms
(four consecutive exports). The model preserves a crystal only while its
silhouette is legible to it, which means the merge has to be invisible to
the model.

So the embedding is applied **after** the augment, exactly the way the
vein ores apply their relief after the augment. `gem_embed_apron` works on
the augmented tile's **own pixels**:

- **rock dabs ON the crystal rim** — soft-edged discs of the local rock
  colour, sampled from just outside the crystal, stamped over its outer
  rim, so rock-coloured rubble interrupts the crystal's edge;
- **gem dabs ON the adjacent rock** — dabs of the local crystal colour
  stamped a few pixels outward, so the gem spills into the rock;
- **the contact crevice** — a narrow dark ring just outside the rim,
  modulated by the rock's own texture contrast, so it reads as the rock's
  crevice rather than a drawn outline;
- **the groove fix** in the height field (which is also post-augment): the
  dip is carved into the *rock* around the crystal.

Both sides of the boundary therefore carry the model's micro-detail —
which is what merges them — and the crystal stays a legible object. The
overlap is verified in both directions by
`test_boundary_is_an_apron_not_a_line` on a synthetic two-material tile.

### 3. Placement: clusters in the rock's crevices

Crystals are grouped into **clusters of 2–4** and the cluster centres are
biased toward the host rock's crevice network — the same `cavity_field` the
ore veins use — so the gems sit *in* the rock rather than on top of it.

**Target gem coverage: 20–35% of the tile** (against today's 54–58%).

Coverage is *measured and enforced*, not assumed. Because the crevice bias
rejects a different fraction of clusters per material, a fixed cluster count
lands on a different coverage for each gem — measured across emerald, ruby
and crystal: 17.2 / 23.3 / 28.8% at 250 / 320 / 400 clusters, but ruby
reaches 23.0 / 28.5 / 31.7% at the same counts. A fixed count cannot hold a
band.

So the generator places clusters in a fixed seeded order and **measures the
accumulated coverage as it goes**: it keeps adding clusters until the
coverage reaches 22%, and stops there. It never exceeds 40%.

The coverage is measured on the **256-equivalent** mask (the 512 mask
area-averaged down), because 20–35% is a property of the *shipped* tile:
the fine class survives the 512→256 halving differently from the hero
class, so a 512 measurement is not a 256 measurement.

The measurement is taken **after every crystal**, not every batch: the hero
crystals are large (2.3% of the tile each), so a batch of eight of them
can add 15 percentage points. Measured with a coarse check, `ruby` landed
at 39.1% — over the band; with the per-crystal check every gem lands at
22.0–22.6%.

**Fallbacks, in order, so the band is guaranteed by construction:**

1. the crevice bias rejects a cluster outright;
2. at the hard cap, the bias is relaxed (every cluster is accepted) and the
   loop continues;
3. still short, the fine class's share is raised.

The size-class mix is **per crystal**; the loop adds **clusters**. The
result is deterministic — the same seed, the same order, the same stopping
point.

### 4. Standing proud, and the height datum

The crystals stand slightly proud of the rock. Two things must be settled
that a naive implementation gets wrong.

**The base datum.** A cluster centre is biased toward a crevice, and the
crevice can be deeper than the crystal's roof — the crystal would be
counted in the coverage budget and be invisible. So each crystal is
**seated on the local rock face**:

- `base` = the host height at the crystal's centre (the pocket floor);
- the roof height is raised per crystal so the apex clears the local rim:
  `roof = max(nominal_roof, rim_height − base + clearance)`.

A crystal in a deep pocket is therefore taller, which is what a real crystal
in a deep pocket looks like, and no crystal is ever buried.

**Add or replace.** Inside the crystal's footprint the host height is
**replaced**, not added to: the solved height would otherwise fit itself to
the painted facets and double-count the geometry, and the rock's
micro-noise would survive under the crystal — which is exactly the
"shattered glass" normal this change exists to remove.

So: `h_out = h_solved * (1 − mask) + crystal_height * mask`, and the gem
material does **not** get `_mineral_height`'s raised chroma-footprint
relief — the modelled geometry supersedes it.

**The amplitude.** The shipped height field is in world units
(`height_from_albedo` spans 0.2–5.6), and the final field is the solved
one, rescaled by `adopt_height` to the material's depth anchor. So the
roof amplitude cannot be a fixed number of world units — it must be
**relative to the field it is added to**:

> `roof_amplitude = GEM_ROOF_SCALE × roof_pixels × std(h_solved)`

with `GEM_ROOF_SCALE = 0.85`. Measured across the eight gems:

| | crystal | diamond | emerald | ruby | azurite | fluorite | clear_quartz | sulfur |
|---|---|---|---|---|---|---|---|---|
| crystal / host \|n.xy\| | 1.61 | 1.62 | 1.57 | 1.72 | 1.39 | 1.62 | 1.85 | 1.44 |

The acceptance criterion is stated in *measured* terms, not units:

> the crystal interior's mean |n.xy| must be **≥ 1.35×** the host's.

`azurite` is the hardest case: its host rock is the noisiest of the eight
(its own mean |n.xy| is 0.52 against 0.28 for `clear_quartz`), so its
crystals have to work hardest to stand out. The interior's saturated
pixels — 4% to 21% depending on the material — are the **facet ridge
lines**, which are the crystal's specular edges: the glint is the feature,
not a blown-out facet.

The shipped height feeds the normal, AO, cavity, wetness and `_height`
channels, so all of them pick up the volume from one field, as today.

### 5. Albedo: facets painted, contrast encoded chromatically

The facets are painted directly into the albedo: the gem palette colour per
crystal, modulated by the facet's `N·L`, with a crystal edge highlight
where the facet normal changes.

**Two findings from the prototype, both hard requirements:**

- **Luminance-only facet contrast is flattened away.** `flatten_albedo`
  (`line 586`) preserves chromaticity exactly but damps *luminance*
  contrast to 40%. A facet distinction carried only by brightness
  therefore mostly disappears in the shipped tile. Facet differentiation
  must be encoded **chromatically** as well — the lit facets shift toward
  the palette's brighter entry and the shadowed ones toward the darker
  entry, so the separation survives the flatten.
- **Near-white palette entries turn the gems into confetti.** With a third
  "highlight" palette entry near white and crystals picking it often, the
  tile filled with pale specks that all read as the same white sparkle,
  regardless of the gem's colour. The palette's third entry is a
  *bright saturated* colour, not a near-white, the tone distribution is
  weighted 30% dark / 50% mid / 20% bright so the gem's own hue dominates,
  and the facet's chromatic shift is kept modest (a lit facet reaches at
  most 28% of the bright entry) so it marks the facet rather than bleaching
  the crystal. The crystal edge highlight stays modest too (0.18) — it
  marks the facet boundary, it does not bleach the crystal.

### 6. The gem mask drives the PBR channels

A per-material gem mask (the crystal footprint) replaces the chroma
footprint as the driver for the material's special channels:

| channel | host | gem |
|---|---|---|
| roughness | 0.95 | the game's declared roughness for that material, clamped to ≤ 0.55 |
| emissive | none | the gem colour, weighted by `EMISSIVE_CLASS` |
| transmittance | the opaque rock value | the crystal's translucency |

The roughness endpoint is read from the default pack's TOML
(`parse_rough`) rather than hardcoded — the game already declares
`diamond 0.04`, `ruby 0.08`, `emerald 0.11`, `crystal 0.12`,
`clear_quartz 0.10`, `fluorite 0.18`, `azurite 0.43`, `sulfur 0.88`, and
the shipped map should not disagree with it.

**The TOML scalar must not be rewritten for gems.** `main()` rewrites
`roughness = {surface_roughness}` — the *mean* of the shipped map — and the
engine reads that scalar. A bimodal map (22% gem at 0.1, 78% host at 0.95)
has a mean of ≈0.76, so `diamond` would ship as `roughness ≈ 0.8` instead
of the game's `0.04`: glossy in the map, matte in game. For gem materials
the exporter must leave the game's declared `roughness` in place.

`transmittance_data` currently keys its translucent branch on the
`crystal`/`halite` **family**. Because the gems move to `dark_rock`, that
branch must be re-keyed on the **material set** — and only on the six gems
whose game TOML says `alpha_mode = "blend"`; `azurite` and `sulfur` are
`opaque` and must not become translucent. For gems the translucency is
mask-driven (the crystal transmits, the rock does not), consistent with the
other channels.

**Emissive** is tinted by the gem's own palette bright entry, not by the
retint target (which is now the host colour), and is confined to the gem
mask. `sulfur` has no `EMISSIVE_CLASS` entry and therefore no emissive —
consistent with the game's black emissive colour for it.

## Registry

A new `GEM_SPEC` registry, parallel to `ORE_VEIN`:

```python
GEM_SPEC = {
    "emerald": dict(host="#476659",
                    palette=("#155F3B", "#25C86A", "#4BFF96"),
                    alt="#4FE0A6"),
    ...
}
```

- `host` — the derived dark gem-tinted rock (stored so the pack is
  reproducible without re-deriving it).
- `palette` — three **saturated** entries, dark / mid / bright; no near-white
  entry (§5). The tone is chosen per crystal from a low-frequency field, so
  neighbouring crystals share a tone (coherent patches, like the vein's
  `which` field).
- `alt` — the second mineral phase: applied to ~20% of crystals by a
  low-frequency field, exactly as `ORE_VEIN`'s `alt` works.

The size-class weights and the 20/50/30 tone mix are **global constants**,
not per gem.

`SIGNATURE` keeps its 13 names; the eight gem entries change
`mode="crystal"` → `mode="gem"`. `PHASE1` stays 14 and `ADOPTED_V10` stays
22.

## Rulings on the builder check's open questions

| # | question | ruling |
|---|---|---|
| 1 | roof amplitude in height-field units | relative: `GEM_ROOF_SCALE × roof_pixels × std(h_solved)`; acceptance stated as a measured \|n.xy\| ratio (§4) |
| 2 | is the dark in-game render acceptable; what is the dE floor | the host is derived (§1) and a **rendered dE gate** is added: the worst pairwise rendered dE across the eight gems must be **≥ 7.4**, the current shipped baseline. Measured at the derived host: **8.0** (diamond ↔ clear_quartz, the same pair that is worst today). The swatch formula is unchanged. |
| 3 | roughness map vs the TOML scalar | the exporter must **not** rewrite `roughness` for gem materials (§6) |
| 4 | the crystal's base datum | seated on the local rock face; the roof is raised per crystal so the apex clears the rim (§4) |
| 5 | does the modelled roof add to or replace the solved height | **replace** inside the footprint (§4) |
| 6 | what the coverage loop measures, and the fallback | measured on the 256-equivalent; add clusters until ≥ 22%; cap 40%; then relax the bias (§3) |
| 7 | are the hosts compatible with `retint`'s chip snap | **the builder's 100% claim did not reproduce**: measured 0.0–0.1% of host pixels snapping, on both the `dark_rock` and `crystal` anchors, for all eight derived hosts. No change needed. |
| 8 | the transmittance re-key's scope | re-key on the material set, only the six `blend` gems; mask-driven (§6) |
| 9 | `GEM_SPEC`'s fields and the role of `alt` | `host` / `palette` / `alt`, as defined above; the size mix and tone mix are global |
| 10 | the emissive tint and sulfur | tinted by the palette's bright entry, confined to the mask; sulfur has no emissive |

## What this does not change

- The five vein ores (`wolframite`, `copper_ore`, `iron_ore`,
  `uranium_ore`, `autunite`) — untouched.
- `glass` — it is in the `crystal` family but is a translucent glass
  *surface*, not a gem. It keeps the crystal family anchor and no deposit.
- `salt`, `snow`, `ice`, `anhydrite` — halite, untouched.
- The default pack — never modified. The lighting-lab (`lab_*`) assets
  stay there for the game session's own tests; the exporter simply does
  not carry them into the stylized pack (see below).
- The swatch formula, the roughness scalar for non-gems, and the shipped
  channel set.

### The lighting-lab assets and the pack's load limit

While verifying this change, the stylized pack turned out not to load at
all: `app.game --validate-worldgen` failed with *"Content source text
exceeds its file or aggregate limit"*. The cause is **not** this change —
the **default** pack fails identically, and the default pack is not
touched by the exporter.

The engine admits a pack's content sources under an aggregate byte limit
(`ContentSourceLimits::maximum_text_bytes = 7 × kMaxDescriptorBytes +
kMaxManifestBytes = 102400`). The game session's Lighting Lab commit
(`c5db57be`, "add the deterministic Lighting Lab through normal world
loading") added 11 material descriptors, 2 texture descriptors and a
20 KB world file to the manifest, which pushes the pack over the limit.

Measured, by restoring the default pack from `c5db57be~1`:

- the pre-Lab default pack **validates**, fingerprint `6dbee66b47a65ebc`;
- the current default pack **fails** with the aggregate-limit error;
- the current default pack with the lab's manifest entries and files
  removed **validates again**, same fingerprint.

So the exporter's clone now **drops the lighting-lab assets** from the
stylized pack — their manifest entries, their descriptors and their two
textures — which is what "ignore the lighting-lab assets" has to mean in
practice: the styled pack carries the terrain the game ships, and it
loads. The default pack is untouched, so the game session's own lighting
tests keep working — but their default pack will need the same treatment
before the game can load it.

## Risks

| risk | mitigation |
|---|---|
| the host rock's own micro-normal is noisy and may swallow the crystals | the hero size class (≥16 px across at 256²) is a hard requirement; in the prototype it is the only class whose facets resolve in the normal map |
| facet separation is flattened away by `flatten_albedo` | facet contrast is encoded chromatically as well as by luminance (§5) |
| near-white palette entries bleach the gems into confetti | the third palette entry is bright but saturated, the tone mix is weighted 20/50/30, and the edge highlight is capped at 0.22 (§5) |
| the family move changes translucency, wear level, the augment prompt | each family-dependent branch is audited in the plan: `transmittance_data` (re-key to material), `WEAR_LEVEL` (rock-appropriate wear), `AUG_DETAIL` (the `dark_rock` prompt is right for a rock host) |
| a crystal buried in a crevice still counts toward the coverage budget | the roof is raised per crystal to clear the local rim (§4) |
| the pre-augment tile of 8 materials changes | `HOST_REVISION` → 3, so the augment cache invalidates honestly |
| the new rasteriser is slow | it runs once per gem at 512, over each crystal's own bounding box only; the coverage loop re-rasterises only the newly placed clusters |

## Verification

`tests/test_v15_gem_model.py` pins the properties the design exists to
deliver (thirteen tests):
1. `test_gem_registry_and_family` — the eight gems are `dark_rock` /
   `shatter` / `mode="gem"`; the five ores are untouched; `SIGNATURE` 13,
   `PHASE1` 14, `ADOPTED_V10` 22.
2. `test_gems_have_real_volume` — the crystal interior's height has real
   variance, its mean |n.xy| is ≥ 1.35× the rock's, and it shows ≥ 3
   distinct facet orientations. (Fails on today's flat colour patch.)
3. `test_gem_coverage_is_bounded` — coverage is within 20–35% for all
   eight gems, against 54–58% today.
4. `test_crystal_size_classes_resolve` — all three size classes are
   populated and the hero class clears the resolution floor.
5. `test_crystals_tile_across_the_seam` — a crystal centred on the tile
   edge is bit-identical to the same crystal rolled onto the edge (mask,
   roof and normals). This is the regression test for the tiling bug.
6. `test_boundary_is_an_apron_not_a_line` — on a synthetic two-material
   tile, the post-augment apron puts rock-coloured pixels inside the
   crystal's rim AND gem-coloured pixels on the adjacent rock, in both
   directions, deterministically.
7. `test_crystals_are_not_perfect_geometry` — every crystal carries an
   offset apex, a per-face tilt, a surface ripple and a chipped outline,
   and the class includes the cleaved tables.
8. `test_crystal_is_faceted_not_a_leaf` — the crystal's flank is a flat
   face: along the part of the flank between 30% and 80% of the height
   the profile must be straight. A lens (the old leaf) curves and fails.
9. `test_host_is_gem_tinted_rock` — the host's hue is within 12° of the
   gem's, at less than half its chroma.
10. `test_channels_follow_the_crystal_mask` — gloss, emission and
   translucency are confined to the crystal; the rock stays matte; the
   game's own `alpha_mode` decides the translucency.
11. `test_facets_survive_the_flatten` — the shipped albedo still carries
    chromatic facet separation, and the gem's hue dominates over
    near-white specks.
12. `test_gems_stay_distinguishable_after_the_render_tint` — the worst
    pairwise rendered dE across the eight gems is ≥ 7.4, the current
    shipped baseline.
13. `test_lab_assets_are_not_registered_in_the_pack` — the lighting-lab
    assets are dropped from the cloned pack's manifest.

The v14 suite keeps its ore tests and gains one change: the leaf-stamp
machinery (`signature_overlay`, `shard_halfwidth`) is **gone**, because the
gems were its only consumer, so `test_no_leaf_silhouette` now pins its
absence and `test_stamped_shards_are_angular_not_leaf_shaped` was removed
(the geometry it measured no longer exists).

Plus the standing pack gates: 63 materials × 12 channels, 778 PNGs, 0
dangling descriptors, `PHASE1` 14, `ADOPTED_V10` 22, worst pairwise albedo
|corr| ≤ 0.90, deterministic export, default pack untouched, and the
`app.game --validate-worldgen` fingerprint.

## Approaches considered and rejected

- **Cavity-vein gems** (reuse the v14 ore model, re-tuned). Cheapest and
  most consistent with the ores, but it produces a *painted vein* — no
  volume, which is the defect the user named explicitly.
- **Faceted solids, flush** (crystal faces level with a sawn rock face).
  Gives real facets but no protrusion; reads as a pattern in the rock
  rather than a crystal in it.
- **Keeping the current shard stamp, just sparser.** Removes the carpet but
  keeps the flat-patch geometry and the missing volume.
- **A neutral host** (no gem tint). Collapses every gem toward the same
  grey at gameplay distance — the same failure the v14 spec measured for
  the ores (copper↔uranium dE 5.8 against a baseline of 19.2). The gem's
  own hue at low chroma is what keeps them apart.

## 4. v16 addendum: unified finishing (2026-11-13)

A whole-pipeline review found that the gem work had left the finishing layer
with two conventions and with channel ownership that stopped at the apron.
The rules that now hold for every material:

- **One normal convention.** `channels.normal_strength(size)` (4.0 per
  128 px) is used by the solver's fit AND its slope integration, by the
  adoption clamp, by the encoder and by the manifest. Before this, adopted
  materials were clamped at one slope scale and encoded at another — they
  shipped 2.4-3.1x the default pack's relief; they now ship inside the
  0.60-1.60 band and the manifest records the measured encoded value.
- **Ownership follows composition.** The boundary apron returns the
  ownership it creates (blended by each dab's alpha), ore veins return the
  footprint they paint, and gloss/emission/transmission key on those masks.
  A rock-coloured dab is not glossy; a gem dab inherits the crystal's
  channels. The same rule removed the 0.30 transmission the gem host used
  to ship (now 0.04; the crystal carries 0.66).
- **The cavity channel means what it says.** Bright = crevices. The AO
  cavity band darkens pits, not peaks, and a nearly-flat blur is no longer
  min-max amplified into a full-range broad term.
- **Modelled relief is an explicit departure.** Ores and gems add their
  relief after the clamp; the manifest reports both anchor and shipped
  normal so the departure is visible, not implied.
- **Sampling is periodic everywhere.** The gem seating neighbourhood is
  wrapped like the rasteriser; a ridge across the seam raises an edge
  crystal exactly as it does in the interior.
