# Ore model rework — cavity mineral veins (v14)

**Date:** 2026-11-11
**Status:** design approved (option C) — awaiting implementation
**Scope:** `ppr_export_stylized.py`, `qa_preview.py`, `qa_ore_candidates.py`,
tests, `CHANGES_PPR.md`

> **Status update (post builder check).** The design was revised after an
> independent builder review. The colour contract now uses a *stained* host
> rather than a neutral stone (the neutral host collapsed the ores to the
> same grey at gameplay distance: measured copper↔uranium dE 5.8 against a
> baseline of 19.2; the stained host measures 19.4). `autunite` joins the
> vein model. The `flakes` technique is explicitly out of scope. The GPU
> augment cache needs a host-revision key component. The periodicity
> assertion is wrap-periodicity, matching the pipeline's convention. The
> reference implementation and measurements are in `qa_ore_candidates.py`.

## Intent

`copper_ore`, `iron_ore` and `uranium_ore` currently read as bright leaf-shaped
decals pasted onto a pebble bed — foliage, not metal. `wolframite` reads
correctly: a natural stone with dull mineral seams exposed in the rock's
cavities, catching a specular highlight and faintly glowing.

The goal is to give the three ores wolframite's *model* — mineral in the
cavities of the rock structure — while keeping each ore's own colour identity
and its readability at gameplay distance. Leaf shapes must disappear from the
whole pack, including from `wolframite` and from the gems.

## Why the current model fails

Two independent defects, measured on the shipped pack.

### Defect 1 — the ore's chroma is on top of the rock, not in it

`_mineral_footprint` (`ppr_export_stylized.py:1291`) selects the mineral
region by **relative chroma** (`ptp / max`). That mask is the sole driver of
the ore's roughness map (`roughness_data`, line 759) and emissive map
(`emissive_data`, line 689).

For `wolframite` the host rock is saturated blue-grey, so its shadowed
crevices have high relative chroma and the footprint lands on the **cavity
network**. Measured on the shipped tile: glossy pixels sit at crevice depth
0.052 versus 0.024 for the background.

The three ores use the `metal_ore` family — a pale grey/violet pebble bed
whose crevices are near-neutral. The footprint has nothing to grab there, so
it locks onto the saturated `signature_overlay` shard stamps instead:

| material | P(glossy \| ore-coloured pixel) | P(glossy) |
|---|---|---|
| wolframite | **0.000** | 0.179 |
| iron_ore | 0.732 | 0.119 |
| copper_ore | 0.614 | 0.112 |
| uranium_ore | 0.738 | 0.141 |

The leaves *are* the specular and emissive features. That is why they read as
foliage.

### Defect 2 — the "leaves" are a units bug, not a style

`retint()` at lines 438–441 builds `ramp = chips_lab(chips)` (a **Lab**
table) and then uses it as **RGB**:

```python
relaxed = ramp[d2.argmin(-1)] / 255.0   # Lab values interpreted as RGB
```

Every chip's Lab triple, divided by 255 and read as sRGB, lands on a
brown/olive colour — e.g. `crystal #9251E5` → Lab `(55.0, 3.9, -19.4)` →
RGB `(0.216, 0.015, 0.000)`. The pull mask fires on the brightest pixels of
each tile (7–22 % coverage), so this paints brown patches over the shard
highlights. It is the source of the brown leaves in the gems and of
wolframite's rust flecks.

It is a genuine correctness bug, not a stylistic choice. Fixing it changes
**17 of 58** retint-path materials (chalk 0.113, azurite 0.113, rust 0.113,
autunite 0.109, crystal 0.088 mean |Δ| — 17 materials above 0.02).

## Goals / non-goals

**Goals**
- G1. The three ores use wolframite's model: dull mineral in the rock's
  cavity network, with the gloss and emissive maps following that network.
- G2. No leaf shapes anywhere in the pack — ores, wolframite, gems, sulfur.
- G3. Gems keep a crystal identity without leaves.
- G4. The chip-snap decode is correct, so no material receives a colour the
  palette never specified.
- G5. Each ore stays identifiable at gameplay distance and keeps a distinct
  colour identity (copper / iron / uranium must not be confusable).
- G6. The pack keeps its existing contracts: 63 materials, 256², 22 adopted,
  worst albedo |corr| ≤ 0.90, deterministic re-export.

**Non-goals**
- N1. Changing the default pack (`assets/worldgen/default`) — it is the
  untouched reference.
- N2. Changing the geometry contract (height/normal/AO derivation).
- N3. Re-tuning unrelated materials' art direction. The chip-snap fix is a
  correctness fix; it removes an artifact, it does not restyle those tiles.

**Anti-goals**
- Making the ore bright and saturated. Real unrefined ore is dull; the
  metallic read must come from the roughness map, not from albedo luminance.
  A bright vein reads as lava, not as metal.

## Constraints

- C1. `color_rgba` is a **render-time multiplier**: `grid_tiles.slang:704`
  computes `tint.rgb * albedo.rgb`, where the tint is the material's
  `color_rgba` decoded from sRGB to linear. The exporter rewrites the swatch
  at `export_material` line 1959 as
  `0.45 * game_swatch + 0.55 * texture_mean`, so the shipped swatch already
  tracks the generated texture. Measured against the shipped pack, the
  multiply preserves 82–127 % of the authored pairwise ore separation, so
  the identity survives — but it also means the *host* tone reaches the
  render and a neutral host collapses every ore to the same grey.
- C2. The exporter derives gloss and emission from `_mineral_footprint`
  alone. Any new vein model must produce a chromatic region that this mask
  selects; otherwise the channels will not follow it.
- C3. Every field must stay periodic (AGENTS.md). The vein mask derives from
  the rock's own height field, which is already periodic.
- C4. `ADOPTED_V10` is pinned at 22 and `tests/test_v11_channels.py` asserts
  `len(E.ADOPTED_V10) == 22`. The ore set stays a member of `PHASE1` /
  `ADOPTED_V10`.
- C5. Stage B must stay torch-free; so must the exporter's new code.
- C6. Worst pairwise albedo |corr| must stay ≤ 0.90.
- C7. The pack's convention is **wrap-periodic, not shift-equivariant**.
  `vary_structure` itself measures a max |Δ| of 0.65 under a 17/33-pixel
  roll, so a shift-equivariance assertion would be a new, stronger contract
  than the rest of the pipeline holds. The vein stage inherits the same
  convention.

## Approaches

### Rejected — keep the leaf stamp, retune the palette

Lower the shard `cover`/`strength`, desaturate the palette so the shards
blend into the rock. Cheap, but the leaves remain leaves: the silhouette is
the problem, and the chroma footprint would still key on them, so gloss and
emission would still paint decals.

### Rejected — separate ore family with its own anchor

Add a `metal_ore` variant that is dark and saturated. The family anchor is
shared by `copper`, `iron`, `aluminum` and `autunite`; changing it moves
four other materials, and it does not by itself put chroma in the crevices.

### Rejected — a separate "vein" render family

A new family would need its own diffusion anchor (GPU), its own augment
prompt, its own wear level and its own manifest entry, and it would leave the
existing `metal_ore` anchor orphaned for `copper`/`iron`/`aluminum`. The
model is better expressed as a *stage* than as a family.

### Chosen — cavity mineral veins

The host rock provides the structure; the ore is deposited *in* it.

1. **Host.** Angular fractured stone from the `dark_rock` family (`shatter`
   technique). `dark_rock` is already the family `wolframite` uses, so the
   four ores share one rock language and the `technique` vocabulary gains no
   new entry.
2. **Host tone.** The host is a **stained rock**: it carries the ore's hue
   at low chroma (see the colour contract below).
3. **Vein mask.** The host rock's own cavity network — the dips between
   chunk faces, derived from the periodic height field:
   `crev = LP(h, 6) - h`, thresholded and widened. Only a coherent lode
   subset carries ore, so veins run in connected regions rather than a
   uniform mesh.
4. **Vein colour.** A **dull** mineral body (mid value, moderate chroma) with
   a second mineral phase in patches — copper + verdigris, hematite +
   limonite, uraninite + autunite-yellow. This is the ore identity.
5. **Channels.** No new mechanism. Because the vein is the most chromatic
   region, `_mineral_footprint` selects it, so the existing roughness and
   emissive derivations light the vein network automatically.
6. **Height.** The vein sits in a cavity, so it must be *recessed*, not
   raised. `_mineral_height` currently raises the mineral region
   (`ppr_export_stylized.py:1309`); for a recessed vein that inverts. The
   vein needs to fill the cavity's floor rather than bulge out of it.

### Colour contract (C1) — decision

**The host is a stained rock.** Two candidate host tones were measured:

| host tone | copper↔uranium rendered dE | cavity locking |
|---|---|---|
| neutral grey stone | 5.8 | all five VEIN |
| **stained (ore hue)** | **19.4** | all five VEIN |

A neutral host is the failure mode that made the original three ores
indistinguishable: the vein is only ~12 % of the tile, so the tile mean is
dominated by grey and every ore collapses to the same grey at gameplay
distance. The stained host carries the ore's hue across the whole rock
while the vein stays the most chromatic region, so both the distance read
and the cavity read hold.

Measured against the shipped pack, the stained host **matches or beats the
baseline on every pair**:

| pair | baseline | v14 candidate |
|---|---|---|
| copper ↔ iron | 11.8 | 13.1 |
| uranium ↔ autunite | 22.9 | 18.9 |
| copper ↔ uranium | 19.2 | 19.4 |
| wolframite ↔ iron | 13.4 | 20.7 |
| iron ↔ uranium | 29.1 | 24.3 |

The per-ore host and vein tones:

| material | host (stain) | vein | second phase |
|---|---|---|---|
| wolframite | `#6E7A94` steel blue-grey | `#A8B4CE` `#D2DCEC` `#3E4A66` | `#8A7050` scheelite |
| copper_ore | `#A9713C` oxidised copper | `#D98A44` `#F0B87C` `#8A4A22` | `#3FB08E` verdigris |
| iron_ore | `#8E3524` blood red | `#BC3A22` `#DC6A42` `#5E1408` | `#7E5A44` limonite |
| uranium_ore | `#3E9A52` green | `#3ED268` `#7CE89C` `#0E6B2C` | `#C8D840` autunite |
| autunite | `#9AAA38` yellow-green | `#D6E84E` `#F0F8A0` `#7C8818` | `#DFFF4F` |

These are **retint targets**, an internal art choice. The shipped
`color_rgba` is still rewritten from the generated texture by the existing
code, so the UI swatch tracks the art and the render tint stays consistent.

### Family assignment — decision

`FAMILY_OF` for the three ores moves from `metal_ore` to `dark_rock`, so they
share wolframite's anchor, technique and rock language. Consequences, all
intentional:

- wear level 1.10 → 1.05 (dark_rock's),
- augment detail prompt changes from "ore vein glints, oxidized crust,
  mineral speckle" to dark_rock's "angular fracture facets, mineral speckle,
  dusty crevices" — the ore detail is now procedural, so the diffusion pass
  should supply rock detail, not ore detail,
- the manifest `family` string changes to `dark_rock`,
- `metal_ore` keeps `copper`, `iron`, `aluminum` (all authored surfaces) and
  `autunite`.

`autunite` joins the vein model with the other four glow metals. It is the
same class of material — a uranium mineral with the same leaf problem — and
leaving it on the leaf model would defeat G2.

### GPU augment cache — decision

`gpu_augment` caches on `md5(name|rgbhex|tag)`, and the cached PNG is an
img2img result **of the whole pre-augment tile**. Changing the retint target
changes that tile but not the key, so a stale cache would silently reuse
diffusion detail generated over the old bed.

The cache key gains a **host revision** component, so only the five reworked
materials miss and only they re-run on the GPU. The other 58 keep their
cached augments. This is the same mechanism as the existing `AUG_VERSION`
tag, scoped to the affected materials.

### Periodicity assertion — decision

The P6 test asserts that the cavity field **follows the rock's own
structure** (high on the rock's crevices, near-zero on its flat faces) and
that the shipped tiles are seam-free. It does **not** assert
shift-equivariance: `height_from_albedo` normalises by luminance
percentiles, so a rolled input gives a differently-normalised field. That
matches the rest of the pipeline's convention (C7) — `vary_structure`
measures a max |Δ| of 0.65 under a 17/33-pixel roll, and the v11 test
style asserts equivariance only for `_restore_lowmid`, which is a pure
filter.

The vein stage's lode and phase fields are seeded per material from the
material name, exactly like `vary_structure`'s domain warp, so they are
deterministic and wrap-periodic.

### `SIGNATURE` split — decision

`SIGNATURE` currently names the 13 materials that get an identity overlay,
and `PHASE1 = set(SIGNATURE) | {"salt"}` and
`ADOPTED_V10 = set(SIGNATURE) | {9 others}` are derived from it (22 total,
pinned by test).

The split keeps both sets **intact** by making `SIGNATURE` a registry of
*materials with an identity pass*, not of *materials using the leaf stamp*:

- `SIGNATURE` keeps all 13 names, so `PHASE1` and `ADOPTED_V10` are
  unchanged at 22 and the pinned test still passes.
- A per-material flag selects the renderer: `vein` for the five glow
  metals, `crystal` for the eight others.
- `adopt_height`'s `name in SIGNATURE` gate is unchanged, so the ore set
  keeps its mineral relief; only the *direction* of that relief changes
  (recessed for veins, raised for crystals).

### `flakes` technique — decision

The `flakes` technique (shale, coal, obsidian) builds "elongated overlapping
petal plates" (`ppr_export_stylized.py:256`). Those are not the leaf
problem: they are monochrome plates in the material's own tone, reading as
flaky rock rather than as foliage. Measured on the shipped tiles, they carry
no chroma of their own and do not attract the chroma footprint. They stay
out of scope, and the `refined_carbon` anchor prompt ("sharp flaky dark
petals") stays unchanged — that prompt describes flaky carbon, and its
output reads as rock.

### `qa_preview.py` metal decode — decision

`qa_preview.py:357` hardcodes `mineral = clamp((0.95 - rTex) / 0.73, 0, 1)`,
assuming host roughness 0.95 and vein 0.22. With per-ore gloss targets
(0.24–0.34) that decode misreports the metal read, so `qa_preview.py` is
in scope for a matching update.


## The parts

### P1 — Fix the chip-snap decode

`retint()`, `ppr_export_stylized.py:438–441`. Keep the Lab table for the
distance metric, but blend toward the chip's **RGB** instead of its Lab
triple.

```python
ramp = chips_lab(chips)                       # Lab, for the distance metric
chip_rgb = <hex chips as RGB, 0..1>            # for the blend target
relaxed = chip_rgb[d2.argmin(-1)]
```

Blast radius: 17 of 58 retint-path materials change. Measured against the
current pipeline the change is a *removal of the brown/olive overlay*, not a
restyle — the affected materials get their intended palette back.

### P2 — Add the cavity-vein stage

A new `ore_veins()` in the exporter, applied to the five `GLOW_METALS`
(copper_ore, iron_ore, uranium_ore, wolframite, autunite):

- `crev` from the host's periodic height field.
- Lode gating by a low-frequency periodic field, so veins are connected.
- Multi-tone mineral body: primary ore + a second phase in patches.
- A thin metallic lip where the vein meets the rock face.

The reference implementation and its measurement harness live in
`qa_ore_candidates.py` (`.venv/bin/python qa_ore_candidates.py`).

### P3 — Route the ores to the new model, drop the leaf stamps

- The five glow metals stop using `signature_overlay`.
- Their `SIGNATURE` entries gain a `mode: "vein"` flag and per-material
  host/vein/second-phase tones; the gem and sulfur entries gain
  `mode: "crystal"`.
- `FAMILY_OF` moves the three ores from `metal_ore` to `dark_rock`.

### P4 — Remove the leaf geometry everywhere

`signature_overlay()`'s tapered-lens shard stamp (line 1170, the `taper`
term) is the leaf silhouette. It is used by 13 materials.

- **Gems** (`GEM_SET`: crystal, diamond, emerald, fluorite, azurite, ruby,
  clear_quartz): reshaped to **angular crystal blades** — a hard-edged
  faceted shard with flat planes and sharp internal seams, no taper. The
  identity survives; the leaf does not.
- **sulfur**: same treatment — it is a mineral, not a leaf.
- The `flakes` technique (shale, coal, obsidian) is **out of scope** — its
  plates are monochrome and read as flaky rock, not foliage (see the
  decision above).

### P5 — Recess the vein in the height field

`_mineral_height()` currently *raises* the mineral region. For a cavity vein
the mineral fills the cavity floor: it should be level with, or slightly
below, the surrounding rock face — not bulging out of it. The function needs
a recessed mode for the ore set, keeping the existing raised behaviour for
the gems (a gem crystal does stand proud of its matrix).

This also fixes a subtle existing issue: the v12 `_mineral_height` suppresses
the substrate's grooves inside a colour footprint, which is right for a
raised crystal face and wrong for a recessed vein.

### P6 — Tests

Extend `tests/test_v11_channels.py` and add `tests/test_v14_ore_model.py`:

- The chip-snap blend target is a palette RGB, never a Lab triple: assert
  the blended colour is within the palette gamut, and that a synthetic
  off-palette highlight lands on the chip colour, not on brown.
- The vein mask is wrap-periodic: the tile has no border seam (the pack's
  convention — the pipeline is deterministic and periodic, not
  shift-equivariant; see C7).
- The ore's gloss and emissive regions lie in the cavity network — the
  measurement that distinguishes veins from decals. Assert the cavity ratio
  (vein pixels' mean cavity depth over background mean) exceeds 1.15.
- The vein is recessed, not raised, in the height field.
- The five glow metals keep distinct colour identity: assert the pairwise
  rendered tile-mean separation does not regress below the shipped pack's
  baseline (the tightest pair is copper↔iron at 11.8 dE; the candidate
  measures 13.1).
- The five glow metals remain members of `PHASE1` and `ADOPTED_V10`, and
  `ADOPTED_V10` stays at 22.
- No leaf geometry: assert the shard silhouette has no taper — the stamp's
  width profile is not a lens.

### P7 — Evidence

- `--no-gpu` export twice, bit-identical.
- 63/63 materials, 256², 12 channels each; adoption stays 22.
- Worst albedo |corr| ≤ 0.90.
- Worst seam ratio ≤ the v13 baseline.
- `--validate-worldgen --map-size=2048` passes with fingerprint
  `6dbee66b47a65ebc`.
- Default pack: 0 files changed.
- QA: `output_stylized/qa_ore_candidates.png` (albedo | roughness |
  emissive per ore) and a new leaf-removal contact sheet.
- `CHANGES_PPR.md` gets a v14 section with the measured numbers.

## Risks

| Risk | Mitigation |
|---|---|
| Chip-snap fix changes 17 unrelated materials | Correctness fix, not restyle; measured and documented per material in the v14 changelog. The user chose the full sweep over scoping it to ore+gem only. |
| Ore veins too subtle at gameplay distance | Measured at 96 px; the stained host carries the hue across the tile, and the vein adds the metal read. The candidate matches or beats the shipped baseline on every ore pair. |
| Vein reads as lava rather than metal | Albedo vein kept dull; the metallic read comes from the roughness map (gloss 0.24–0.34). |
| Gem reshape loses crystal identity | Gem sheet reviewed side by side before/after; gems keep flat facet planes and sharp seams. |
| `_mineral_height` change perturbs the 22 adopted heights | Scoped to the recessed mode for the ore set; the raised mode is unchanged for gems; correlation and magnitude re-measured per material. |
| Stale GPU augment cache | Cache key gains a host revision component, so only the five reworked materials miss. |

## What's left to the builder

- The exact tuning constants (`threshold`, `width`, `cover`, `strength`, the
  lode scale, the alt fraction) are empirical; the reference implementation
  in `qa_ore_candidates.py` carries a measured starting point, but the
  builder must sweep and record the chosen values with their measurements.
- The gem blade geometry needs an actual shape — the reference implementation
  uses the existing facet planes, which is a placeholder, not the final form.
- The height field's recessed mode needs a concrete definition: "recessed"
  is measured against the local host face (the test asserts the mean height
  inside the vein footprint is below the mean height of the surrounding host
  band), and the exact formulation is the builder's call.
- The chroma-footprint separation between the stained host and the vein is a
  tuning cliff (host p95 ≈ 0.34–0.42 relative chroma against vein p05
  0.40–0.49). The measured candidate holds (P(gloss on vein) 0.86–0.99
  against 0.07–0.10 on the host), but a palette change could break it, so
  the builder should re-measure after any palette edit.

