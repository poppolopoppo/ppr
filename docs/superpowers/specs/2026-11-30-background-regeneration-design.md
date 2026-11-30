# Background regeneration and Catmull-Rom sampling

Status: design for owner approval. Nothing generated or published yet.

## Intent

The four backdrop layers are ugly at play scale and break up when magnified.
They were authored to be shapeless, and they are 512² BC7. The owner wants them
regenerated as readable decor, at 1024², and wants the magnification filter
switched from the current cubic B-spline to Catmull-Rom.

The concept reference is `docs/PPR.png`: a cutaway diorama with stratified rock,
broken ledges, rubble, crystal pockets and water. The backdrop sits behind that
playfield and must not compete with it.

## Goals

- Backdrops read as geology (strata, ledges, rubble, crevice shadow, occasional
  crystal pockets), not abstract value wash.
- 1024² source, 11 mips, still exactly grayscale and still tinted only by the
  probe light.
- Catmull-Rom magnification that is sharper than the current B-spline.
- Byte-identical repeat generation; QA and publish follow the existing
  candidate-bound path.
- No change to terrain textures, layers, parallax, alpha semantics or lighting.
- Implement the generation report recorded in the 2026-11-30 exception policy
  for the new backdrop cohort, replacing per-texture hash rows.

## Non-goals

- No colour in the backdrop; the lighting still owns blue/amber/violet.
- No new layers, no change to `asset-background_*.toml` layer order or periods.
- No 2048 cohort.
- No change to the fog gains beyond what is already committed.
- No terrain/material recook.

## Anti-goals

- A backdrop that reads as a competing scene, a tunnel mouth, a horizon, or a
  painted light source.
- A filter that rings visibly on hard silhouettes.
- A silent QA exception or a published texture that is not bound to its report.

## Current behaviour

- `forge/anchors.py:52-136`: SDXL-Turbo txt2img, `size=512`, 4 steps,
  guidance 1.0. The prompt prefix asks for "abstract shapes", and the per-layer
  text asks for "no traceable outline", "no countable hollows", "no distinct
  shape". The negative prompt bans stalactites, boulders, landscape, horizon
  and tunnel entrances. The abstraction is authored.
- `forge/channels/albedo.py:138-180`: the generated RGB is reduced to one
  luminance field, mapped onto seven authored percentiles, given the 512² alpha
  stencil, and wrap-smoothed. Output is exactly grayscale.
- `forge/run.py:95-114`: backgrounds are special-cased; `background_rgb` and
  `background_rgba` both hardcode 512.
- The CLI has no backdrop selector: `forge generate` selects with `--material`,
  `_groups()` rejects non-materials, and backgrounds are emitted only by an
  unfiltered run (`forge/run.py:255`). `cook`/`validate` resolve through
  material appearance, which no backdrop has, so a 12-asset cohort currently
  cannot produce an approvable QA report.
- Eleven of the twelve shipped backdrops carry 91 hash-scoped exception rows
  (worst: `background_frontier_caverns` at 4.59× the limit).
- The alpha stencils are two-level binary cutouts, not soft masks; at play
  scale the stencil, not the interior RGB, is the visible silhouette.
- Cook: BC7 DDS, 512², 10 mips (`assets/worldgen/default/textures/background_*.dds`).
- `assets/shaders/grid_background.slang:92-131`: magnification uses the
  Sigg-Hadwiger four-tap cubic B-spline through the linear-wrap sampler.
- `forge/diffusion/sampler.py`: circular U-Net/VAE convs, phase-correct VAE
  downsampler, verified VRAM ladder with sequential offload and slicing.

## Approaches

### Art direction

1. **Cutaway geology** — strata bands, erosion, broken ledges, rubble fans,
   crevice shadow; distant = far haze wall, caverns = receding shelves,
   formations = chunky outcrops, backwall = near rock face. Readable, stays
   behind the playfield.
2. **Cave architecture** — arches, pillars, stalactite ribs, crystal clusters.
   Stronger decor, risks a tunnel-mouth focal point and competing silhouettes.
3. **Industrial backdrop** — pipes, girders, machinery. Contradicts the concept
   art, which puts industry in front and rock behind.

Picked: **1 with a little of 2** (strata and rubble as the body, a few crystal
pockets as value accents). This is the builder's recommendation, pending the
owner's confirmation on this document.

### Filter

The four-tap trick is exact only for kernels with non-negative weights, i.e.
cubic B-spline. Catmull-Rom has negative lobes, so:

1. **Nine-tap Catmull-Rom** (three bilinear taps per axis, `w0 / w12 / w3`).
   Exact for the 4×4 neighbourhood, no texture-format change, 9 fetches per
   layer instead of 4.
2. **Four-tap Catmull-Rom with a checkerboard-signed source texture**
   (Csébfalvi 2018). Four fetches, but needs a new cooked signed texture
   representation, a decode step and a sign pattern, plus QA for a second
   colour variant.
3. Keep B-spline and sharpen afterwards. Not exact Catmull-Rom and adds a
   second filter stage.

Picked: **nine-tap Catmull-Rom**. It is the practical exact implementation and
keeps one texture representation. The four-layer backdrop makes the extra five
fetches acceptable; the background is a small fraction of 4K fill.

### Resolution

1024² (owner decision), 11 mips. 2048 was rejected: it multiplies cook and QA
work without addressing the silhouettes that make the current art ugly.

## Decisions

Owner:

- Exactly grayscale, lighting owns colour.
- 1024², not 2048.
- Luminance range B: widen each layer's span to
  `clamp(2 × current, 24, 56)` codes around the preserved p50, clamped to
  112–184.

Builder (flagged for review):

- Direction 1 with crystal accents.
- Nine-tap Catmull-Rom.
- 1024 stencils re-authored from the new geology, not merely enlarged.
- Backdrop-only cohort selector and QA inventory scoped to those 12 assets.
- The generation report replaces the hash-scoped exception rows.

## Design

### Prompt set

Rewrite `BACKGROUND_PROMPT_PREFIX` to ask for readable mineral geology under
flat even illumination, still seamless and grayscale. Remove "abstract shapes"
and the no-outline language. Per layer, name the structure:

- **distant**: layered sedimentary wall seen through haze, broad bands, erosion
  channels, low contrast, no single focal object.
- **caverns**: receding stratified shelves, broken ledges at several depths,
  deep crevice shadows, a few rounded rubble piles.
- **formations**: chunky eroded outcrops and rubble fans, angular ledges,
  sparse stone debris, readable silhouettes against pale haze.
- **backwall**: near rock face with visible strata, fractured slabs, drill
  scars, small crystal pockets.

`hollows_*` keeps the same language with concave shoulders and hollows;
`lighting_showcase_*` stays quieter (it is a lighting fixture) but uses the same
geology words. Update `BACKGROUND_NEGATIVE`: keep colour, lighting, text and
frame bans; allow boulders, rubble, ledges, strata and crystal pockets; keep
tunnel entrances and horizons banned so the backdrop cannot become a competing
scene.

The exact wording is the builder's; the rule is that every layer names a
geological structure and none names an abstract field.

### Stencil silhouettes

The stencils are two-level binary cutouts and are the layer's visible shape, so
enlarging them without change would preserve the abstract silhouettes that the
owner called ugly. Re-author them at 1024 to follow the new geology: derive the
coverage from the generated structure (a structure/coverage pass with the same
periodic generation), keep the two-level contract (zero plus one constant
level), and keep the coverage fraction in the current per-layer band so layer
ordering and parallax still compose as now. Update
`test_structure_inputs.py`'s exact-stencil-bytes contract and the backdrop edge
QA to the new stencils. If the owner vetoes re-authoring, fall back to
`_wrap_resize(..., BICUBIC)` of the existing stencils and say the silhouettes
are unchanged.

### Generation at 1024

- Add a backdrop size constant (1024) and pass it to `background_rgb`;
  `txt2img` already accepts `height`/`width`.
- Parameterize `background_rgba` by size; validate `rgb` and the stencil at
  that size. Wrap-resize the 512 stencil to 1024 with
  `_wrap_resize(..., BICUBIC)` so the coverage edge stays toroidal.
- Keep the seven-percentile luminance curve, the spread guard and the
  `_wrap_gauss_np` post-filter unchanged.
- Feasibility gate: one 1024 background on this host (RTX 2080, 8 GB) before
  the cohort. If it OOMs, enable the existing VRAM ladder; if quality collapses
  (duplicated motifs), stop and report rather than silently dropping to 512.

### Cook and publish

- The encoder already takes the source extent and emits mips through 1×1, so
  1024 produces 11 mips with no cook change beyond the input size.
- Add a backdrop selector (`--background`, as the legacy
  `scripts/Generate-WorldgenAssets.py` had) to `generate`, `cook` and
  `validate`, and scope the QA inventory to the selected cohort. A 12-asset
  cohort must produce a clean inventory and an approvable report; a full
  196-asset reproduction is rejected because it would recook untouched terrain
  and make unrelated bytes.
- Regenerate the 12 backdrop DDS only; terrain DDS are untouched.
- Re-run `forge validate`; `forge publish` stays stage → validate → receipt →
  rename.
- Run the headless `--validate-worldgen` closure for the affected profiles.

### Exception: generation report

`tools/texture-forge/docs/evidence/2026-11-30-exception-policy.md` records the
owner decision that the next required exception becomes a generation report
rather than a hash bound to every texture. This cohort is that next exception.
Implement the report: record the cohort identity, seed, model profile and
quality measurements once, replace the 91 hash-scoped rows, and update
`publish`'s approval contract to accept the report. Keep the r3 exception as the
record for the already-published cohort.

### Owner decision: luminance range (B)

The owner chose **B, widen moderately**. The authored percentiles pin each layer
to a narrow span (frontier distant 150→166, showcase distant 157→165; hard
clamp 112–184), so the generated field cannot express crevice shadow or crystal
accents at the current curve.

Rule: for each backdrop stem, keep p50, set the p5–p95 span to
`clamp(2 × current span, 24, 56)` codes, and clamp the result to 112–184. The
seven values are then recorded in `authoring/structure/calibration.toml` and
reviewed as data, not generated at runtime. The colour contract is unchanged:
the field stays exactly grayscale and the probe light still owns hue.

### Catmull-Rom

In `grid_background.slang`, replace the B-spline pair reconstruction with the
nine-tap Catmull-Rom:

```
f  = frac(uv * extent - 0.5)
w0 = f * (-0.5 + f * (1.0 - 0.5*f))
w1 = 1 + f*f * (-2.5 + 1.5*f)
w2 = f * (0.5 + f * (2.0 - 1.5*f))
w3 = f*f * (-0.5 + 0.5*f)
w12 = w1 + w2, offset12 = w2 / w12
```

Sample the three x positions (left texel, interpolated middle pair, right
texel) at the three y positions and weight by the outer products. Guard
`w12 == 0`; clamp RGB to ≥ 0 and alpha to [0, 1] because Catmull-Rom
overshoots. Keep the existing fade to gradient/mip filtering above one texel
per pixel, and keep the wrap sampler.

The constant-texture test values are unchanged because the weights sum to one;
the sampling test should still exercise a magnified fixture.

### Determinism and evidence

- Same seed, model profile, steps and guidance for both runs; repeat into a
  fresh directory and compare generated PNG, packed PNG and cooked DDS
  byte-for-byte.
- Review the cohort at the opening camera and a close play view, with the fog
  and lighting unchanged.
- Move `Asset.Render.Gates.Tests.cpp`'s `background_magnification_matches_wrapped_cubic_reference`
  from the cardinal B-spline basis to the Catmull-Rom basis, and keep the
  constant-texture receiver assertions.
- Capture GPU cost of the backdrop pass before and after the filter change at
  4K/P1 if the branch comparison harness is available.

## Risks

- SDXL-Turbo at 1024 on 8 GB: the main feasibility risk.
- Four-step guidance 1.0 may not follow the richer prompts; wording may need
  one review pass.
- Catmull-Rom overshoot on hard silhouettes; clamping and the mip fade limit it.
- Stencil enlargement softens coverage edges.
- Gray-only geology may still read flat until the lighting and fog are judged
  together; that judgment happens after this change, not inside it.

## Rollback

Revert the asset commit (12 DDS plus the descriptors if touched) and the shader
commit. The previous cohort and the previous filter remain in Git.

## Revision 2026-11-30 (owner)

- The farthest layer's fog gain is **0.75**, not 0.30. The smaller per-layer
  steps keep a 70–80 % brightness range, so distance still separates the layers
  without flattening the backdrop.
- The **four-tap cubic B-spline** is restored for magnification. Nine-tap
  Catmull-Rom did not prove substantially better and costs 36 texture samples
  per invocation versus 16. Keep the post-BC7 luminance reconstruction so the
  decoded backdrop stays exactly grayscale.
