# Implementation plan — explicit all-terrain transport (option B)

**Status:** revised after two independent reviews. Review records:
`docs/superpowers/plans/2026-11-24-explicit-terrain-transport-review.md` and
`…-review-2.md`.
No engine code, content, tests or other files were changed by this plan.

Accepted decisions preserved unchanged: all-terrain translucency (option B);
explicit per-cell role; transmittance/optical-depth sink; delta-transmission
single scatter precomputed per cell; CH `weight_sum` restoration and halo fix;
full HRC overlays including per-probe RGB radiance circles; RC removal as a
merge prerequisite; 30–65 % opacity retune with per-element variety; CH
anisotropy follow-up; the corrected Windows/D3D12 merge gate (no platform
limitation, no retained RC).

## Review resolution map

| review blocker | resolution |
|---|---|
| 1 medium policy vs tests | ordered truth table §0.2 used verbatim by P2 and the tests; `lab_glass` σ=0 confirmed |
| 2 scatter double opacity / feedback | §0.5: transmissive media publish the scatter asymptote; dense cells publish zero scatter and gather prior CH at the incident face. Tests cover sink depth, sealed-baffle leakage and bounded growth over four-quadrant cycles |
| 3 cutoff / error contract | exact-zero termination only, no epsilon; representability cap separated from the `σ·length` clamp; scene-4 survivor plus an above/below-`2^-25` packing pair; opaque-equivalent stated per chord with corrected grazing monotonicity |
| 4 bindings/status | §P2.2 per-entry required-binding manifest checked against reflection; only trace and draw declare the medium; separate RW/SR Slang names; no timing cursor; status where reporting |
| 5 ownership / inspection admission | §P2.3 reader inventory, role migration, separate storage/publication predicates, gated fallbacks, five lifecycle tests, and a distinct submitted-attempt inspection predicate with its reader fence |
| 6 P0a cannot land green | P0a absorbs the whole settings/overlay migration, the persisted-key shim at the real rejection site (persisted layers only), the material inspection fixtures and the settlement stamp; the schedule *include* leaves, not the file |
| P0b coverage gate | production tagged codec is the must-pass leaf; raw-half-T and direct-opacity groups stay as negative controls; entry names via `ctest -N`, leaves via the log; `packInterval` oracles replaced with a half-codec oracle |
| density retune | §P3 cohorts, relative uplift (no universal floor), jointly attainable bands, population-only spread, explicit migration cohort, jitter eligibility |
| P4 / overlay mismatch | §P4 explicit DC test + measured drift tolerances, specular bit-identity, no universal 1e-6 claim |
| P6 choices | §P6 pixel-first half-width, per-set tie colour, appended enum with its shader/UI branch |
| baseline / A/B deltas | archive before P0a; §P2.5 and test 10 list finite-depth walls, jitter, scalar filtering and `sin4` AC as allowed deltas |

---

## 0. The transport model

### 0.1 Role publication (explicit transport input)

One new per-cell word written by the projection:

| word | values |
|---|---|
| `g_cell_role[i]` | `0 = empty`, `1 = terrain`, `2 = particle` |

* `resolveCells` (`world_lighting_projection.slang:210-226`) is the only writer.
  It composes the role in the same branch that composes `g_resolved`
  (`g_terrain != 0` → 1; resolved through the winner row → 2; else 0).
* **No clear dispatch.** A full-domain resolve overwrites every cell on every
  attempt, including a zero-particle world (`resolveCells` runs regardless), so
  `clearWinners` does not touch the role buffer. If a future path can skip
  `resolveCells`, that path must add the clear; record the invariant in the
  shader comment.
* The role is a **transport publication**. Consumers: the medium stage and the
  overlays. Presentation retirement (`terrainExcludesDensity`,
  `backgroundCellCovered`, particle occlusion/composite) also reads it so no
  renderer path infers ownership from a fallback winner grid; the particle
  *prepare* stage keeps `g_best_row` + `g_cell_fill` because it needs the
  actual winning row index and the Q16 tangent fill (see §P2.3).

### 0.2 Ordered medium truth table (single authority)

Evaluated once per accepted attempt in the medium stage; the first matching row
wins. `form` means the palette row publishes `kGridSurfaceParticleForm` and
therefore `particleSigma`; `p_sigma` aliases that σ set. `base_sigma` is
`TerrainVisual::sigma`.

| # | role | transport model | form | σ per metre | medium? |
|---|---|---|---|---|---|
| 1 | empty | any | any | 0 | vacuum |
| 2 | terrain/particle | `vacuum` | any | 0 | vacuum |
| 3 | terrain/particle | `absorbing` | yes | `p_sigma` | medium |
| 4 | terrain/particle | `absorbing` | no | `base_sigma` | medium |
| 5 | terrain/particle | `opaque` | yes | `p_sigma` | medium (adopted: one substance, one density) |
| 6 | terrain/particle | `opaque` | no | `kOpaqueEquivalentSigmaPerM` | dense medium |
| 7 | terrain/particle | `unavailable` | yes | `p_sigma` | medium |
| 8 | terrain/particle | `unavailable` | no | `kOpaqueEquivalentSigmaPerM` | dense medium |

`sigmaCell = sigmaPerM * cellSize` with `cellSize = m_cell_size_m`
(validated finite and > 0, §P2.2). Rows 5–8 are total over arbitrary authored
packs, not only the shipped one; the constant is the fallback for any
non-absorbing row without a form. Fill and presentation are **not** part of σ:

* `fill = role == terrain ? 1 : (fillWord == 0 ? 1 : min(1, fillWord/65536))`
* `m_emission = fill * (emission + thermal)`
* `m_scatter = fill * albedo * priorDC` for transmissive media with nonzero
  σ; vacuum and dense cells publish zero (§0.5).

Both non-empty roles of a form row therefore get **equal σ** and differ only in
fill and presentation. The policy test asserts equality, not inequality.

Pack facts used above (verified): 54 diggable terrain rows publish a form;
`bedrock`/`masonry` are `opaque` without a form; `lab_glass` is authored
`absorbing` with `(0,0,0)` σ and is asserted zero in
`game/colony/WorldGen.LightingLab.Tests.cpp:267-272` — it stays optically
vacuum unless content changes. `glass` is `absorbing` with nonzero σ and becomes
a faint medium (intended delta).

`kOpaqueEquivalentSigmaPerM = 64.0` (see §0.4 for what "opaque" means and does
not mean).

### 0.3 Medium record and intrinsic source cache

```cpp
// 16 bytes, stride 16; every word is written for every scene-0 cell.
struct HrcMediumRecord {
    u32 m_sigma;     // RGB9E5 extinction per native cell
    u32 m_source;    // RGB9E5 fill * (authored emission + thermal)
    u32 m_scatter;   // RGB9E5 fill * albedo * priorDC, transmissive media only
    u32 m_flags;     // bit 0: opaque fallback (even when stored sigma is zero)
};
```

`sigmaCell` is **capped to `kHrcMaxStoredSigmaPerCell = 1024.0` before
packing**. This is a *representability* cap, not an opacity policy: without it an
authored finite float σ above RGB9E5's 65408 ceiling would pack as category 2
and could land as 0 (vacuum). It is **not** equivalent to the integrator's
`σ·length` clamp: a cell stored at 1024 still transmits at a short (grazing)
chord (`T = exp(-1024·0.01) = 3.6e-5`), which is physically right for a sliver
of matter, whereas the integrator clamp bounds arithmetic at any chord. The two
caps have different purposes and different constants; neither substitutes for the
   other. `m_source`/`m_scatter` use `rgb9e5PackCategory`: a non-zero category
records `numericRecordFailure(kNumericStageSource, category-1, index)` and
   writes 0 (containment), never a silent overflow. `g_hrc_source` separately
   retains the intrinsic packed source for the inspection/readback path.

The record is declared twice in Slang and backed by **one** allocation:
`RWStructuredBuffer<HrcMediumRecord> g_hrc_medium_out` in `hrcSource` and
`StructuredBuffer<HrcMediumRecord> g_hrc_medium` in trace and draw.
A state transition cannot change a declaration's access type, so
the write root must name the RW declaration and the read roots the SR declaration
(a view pair is created only if a backend requires distinct descriptors). The
same split applies to role: `g_cell_role_out` (projection) and `g_cell_role`
(every reader).

### 0.4 Integrator and stop/sink policy

```slang
TaggedRay integrateCell(float3 sigma, float3 source, float length) {
    if (length == 0.0) return referenceT(float3(0.0), float3(1.0));
    const float3 x = min(sigma * length, float3(kHrcMaxCellOpticalDepth));
    const float3 t = exp(-x);
    const float3 o = select(x <= 0.015625, series(x), 1.0 - t);
    return {source * o, t, o};            // source is an asymptotic radiance
}
```

* `kHrcMaxCellOpticalDepth = 32.0`. Bounds the arithmetic at any chord. Note
  that `exp(-32) = 1.27e-14` is **nonzero in FP32**; it becomes exactly zero
  only when the interval is *packed* to binary16 (smallest nonzero half
  `2^-24 ≈ 5.96e-8`, so values below `2^-25` round to 0). Every statement below
  distinguishes the float walk from the packed publication.
* **Termination is exact zero only.** The `1/256` proposal is withdrawn, and so
  is the later `2^-24` early-out: `2^-24` is a *representable nonzero* half, so
  stopping at `t <= 2^-24` discards a path that the publication could still
  carry, and the residual `t` must not be used to skip cells whose far
  contribution the caller would otherwise compose
  (`near.l + near.t * far.l`). `hrcSegment` therefore keeps only
  `if (all(result.t == 0.0)) return result;`, which fires when a preceding
   `integrateCell` produced exact float zero (the malformed-optics opaque
   fallback or a hard-opaque fixture hit). The cost is bounded: the loop
   already caps at 16 native cells and only
  levels 0–1 and the short draw connectors walk native cells.
* **Error contract.** Traversal introduces **no truncation error**: the interval
  is composed in FP32 and encoded once at the store. The only losses are the
  published representations (binary16 T, RGB9E5 radiance words) and they are
  nearest-rounded, not thresholded. `65504` bounds an *encoded* interval word,
  not the unencoded `emission + scatter` input, which can be up to
  `2 × 65408`; no absolute skipped-radiance budget is claimed from `T` alone.
* **Opaque-equivalent, precisely:** `kOpaqueEquivalentSigmaPerM = 64.0` gives a
  full-cell optical depth of 21.33. `exp(-21.33) = 5.44e-10 < 2^-25`, so a
  **full-cell** chord publishes exactly `T = 0`. A half-cell chord gives
  `T = 2.33e-5` (representable, not zero); a short grazing chord transmits
  *more* (`T → 1` as the chord length → 0), and a long chord through the same
  cell transmits less. It is not a hard opaque hit and must not be described as
  one: tests cover full, half, short-grazing, long-chord, zero-length and
  channel-selective paths, and assert the monotonicity `T` increases as the
  chord shortens.
* `kHrcMaxStoredSigmaPerCell = 1024.0` (representability) and
  `kHrcMaxCellOpticalDepth = 32.0` (arithmetic) are separate constants.
* `kBridgeTapSinkDepth = 8.0` per native cell is the CH/publication sink
  threshold (see §0.5 and §P1); it is orthogonal to both caps above.
* `opaque` remains the malformed-optics fallback and preserves the fixture
  semantics. `hrcSegment` keeps the entry normal for the P2 directional gather.

### 0.5 Diffuse feedback: transmissive scatter and dense hit-face gather

* **Transmissive media** with nonzero σ publish the asymptote
  `m_scatter = fill × albedo × priorDC`. `albedo` is the linear diffuse
  material value; `priorDC` is the angular mean of the prior accepted fine CH
  bilinearly sampled at the cell centre. The integrator applies `(1-T)` once
  for the traced chord. Vacuum publishes zero scatter.
* **Dense cells** have all three decoded per-cell σ channels at or above the
  8.0 sink depth, or carry the malformed-optics opaque flag. The medium writer
  and tracer classify the same packed depth. Dense cells publish zero scatter:
  on a hit the production trace gathers the prior CH on the incident side,
  projects it onto the entry face and adds the fill- and albedo-weighted return
  to the intrinsic source before integration. A finite sink is not a hard
  opaque hit (§0.4). The fixture scenes retain their opaque-only gather path.
* **Iteration and gates:** a black prior yields zero feedback, not necessarily
  a black scene if intrinsic emission is present. After the cold seed,
  four accepted updates refresh all four quadrants; one accepted update is
  not one global scattering order. The phase-end tests compare like phases
  (frames 8 and 16 after the seed) for finite, bounded transmissive growth, and
  use the sealed-baffle and open-room controls in §P2 for directional return.

**Historical, not current policy:** the `openFraction` proposal tried to
limit isotropic wall glow by weighting scatter by the non-sink neighbours.
The binary neighbour set injected cell-scale discontinuities and did not
separate the incident and opposite wall faces. The accepted model removes
`openFraction` rather than tuning that mask.

---

## P0 — Mergeability: settings migration, overlay de-cascade, RC removal

RC goes first so no model edit must be mirrored into a transport that will be
deleted (they already disagree: RC treats the 54 rows as opaque walls).

**Before any edit in this section:** archive the dirty tree *including untracked
textures* (the P0b prerequisite below). P0a is the first code increment and must
start from an archived baseline.

### P0a — Settings + inspection migration (must land green on its own)

Scope is larger than "remove the cascade slider": `m_cascade` and `m_transport`
are positional aggregate members, so every constructor and comparator moves in
this increment.

**Settings / UI / app**

* `game/Game.Config.cppm`: `WorldLightDisplaySettings` loses `m_cascade` and
  `m_transport`; `describe()` loses both `field(...)` entries;
  `lightingInspectionFrom` loses the cascade argument.
* `game/Game.Config.cpp`: stop writing `game.world_light.cascade` and
  `game.world_light.transport` (lines 198-208); drop their help lines
  (240-250).
* `game/Game.Application.cpp`: drop `m_world_light_transport`,
  `m_world_light_transport_generation`, the `WorldLightDisplaySettings`
  aggregate at 7634, the transport argument of
  `setLightingInspectionSettings`, and the transport field of the
  display-exercise snapshot.
* `game/Game.DisplayExercise.cpp`: `lightDraft(sky, diagnostic)`, the
  diagnostics array (drop `jump`, `cascade`), the cascade cases (440-448), the
  `reset_live_picture` case (513), the comparators (84, 104), the log line
  (163) and the JSON baseline (2170-2180).
* `game/ui/ColonyPanel.cpp:1683`: aggregate loses both members.
* **Transport plumbing survives P0a, now fixed to HRC.** `WorldLightingFrame` and
  the editor keep their `m_transport` member (so no request/record path is left
  without a value), but it is no longer fed from settings:
  `ApplicationEditor::m_transport` initialises to `scalar_hrc_pilot`
  (`App.Application.Editor.cppm:111, 328`), `setLightingInspectionSettings`
  loses its transport parameter (456), and the two request copies (1529, 1607)
  and the frame initialisation (2091) keep passing the fixed member.
  `App.Frame.RenderLane.cppm:110` keeps the member for the same reason. P0b
  then deletes the enum, the member, the copies and the frame field together.
* Tests updated in P0a: `Game.Config.Tests.cpp` (761-900 transport/cascade
  round-trips, defaults, unknown-value cases), `Game.UI.Tests.cpp` (1694), and
  the display-exercise expectations that count cases and compare the JSON
  baseline.
* **Material inspection fixtures and the settlement stamp move into P0a**, not
  P0b, because they name the removed members: `App.WorldLighting.Material.Tests.cpp`
  inspection fixture (2366-2790, 2948-2980: `InspectFrame::m_cascade_level`,
  the `g_cascades` binding, the jump/cascade renders) and
  `inspection_settings_reject_unknown_views_and_levels` (2632-2647), plus
  `App.WorldLighting.Settlement.Tests.cpp:1504` (`stamp.m_settings.m_cascade`).
  P0b then only deletes what remains RC-specific in those files.
* `App.UI.Widgets.Display.cppm:86` + `.cpp:735-768`: remove the cascade slider
  and the transport combo; extend the note table for the surviving modes.
* `ELightingDiagnostic`: delete `jump` and `cascade`. `LightingInspectionSettings`
  loses `m_cascade`; `validateLightingInspectionSettings` drops the range check
  and keeps rejecting unknown enum values.

**Persisted-overlay migration (real rejection site)**

`config::resolve<WorldLightDisplaySettings>` rejects unknown keys inside
`game.world_light.*`; `Game.Config.cpp:714` is not that site. Insert an explicit
normalisation step immediately before that `resolve` call, applied to the raw
`world_light_layers` assignments **only for persisted layers** (every layer whose
`m_source` is a file/overlay; the layer built from the CLI via
`config::toLayer(cli, "cli")` is excluded, so an explicit invalid CLI value still
fails as it does today):

1. drop `game.world_light.transport`;
2. drop `game.world_light.cascade`;
3. rewrite `game.world_light.diagnostic` values `jump` and `cascade` to `off`
   (their data source is removed; any other unknown diagnostic value still
   fails);
4. leave every other key and every other namespace untouched, so unrelated
   invalid input remains rejectable.

Tests: load a literal old overlay TOML containing all three keys, resolve with
no diagnostics, save, reload, no diff; a second fixture with an unknown
`game.world_light.bogus` still fails; a CLI `--game.world_light.diagnostic=jump`
still fails (the shim is persisted-only).

**Overlay de-cascade**: `inspectionAvailable`, `renderInspection`,
`encodeInspection_` drop `m_cascades`/`g_cascades`/`g_jump`/`m_cascade_level`;
`world_lighting_inspect.slang` deletes the cascade and jump modes and removes
its `#include "world_lighting_schedule.slang"`. The file
`world_lighting_schedule.slang` itself **stays** until P0b, because
`world_lighting_cascade.slang` and `world_lighting_fine.slang` still include it.

**Expected coverage change:** the display-exercise and UI cases lose two modes
and one atlas level; the settlement stamp stops asserting `m_cascade`. No test
is deleted in P0a.

### P0b — Delete the RC transport

**Prerequisite step (before P0a, not here).** Archive the current dirty tree
(shaders, *and untracked textures*, content and tests) as a scratch branch or
tarball **before P0a starts**. It is the visual baseline, not `20c8b29e`; the P2
A/B and every rollback depend on it. P0b only consumes that archive.

**Shaders deleted:** `world_lighting_cascade.slang`, `world_lighting_trace.slang`,
`world_lighting_visibility.slang`, `world_lighting_hit.slang`,
`world_lighting_source.slang`, `world_lighting_fine.slang`,
`world_lighting_schedule.slang`; test probes
`world_lighting_cascade_probe.slang`, `world_lighting_fine_probe.slang`,
`world_lighting_trace_probe.slang`.

**Kept and shared:** `world_lighting_codec.slang` (`PackedCH`, `CH`,
`SourceMaterial`, `TerrainVisual`, half/RGB9E5 codecs, `packCell`,
`unpackCellMaterial`, `unpackCellTemperature`), `world_lighting_ch.slang`
(`kFineCHEdge`, `angularMean`; the accumulator/fit helpers go with Fine),
`world_lighting_sky.slang`, `thermal_emission.slang`, `numeric_status.slang`,
`world_lighting_projection.slang`, `world_lighting_material.slang`,
`world_lighting_hrc*.slang`, `world_lighting_inspect.slang`, the HRC gate
probes, `world_lighting_backend.slang`, `world_lighting_codec_probe.slang`
(trim the interval/schedule cases only).

**Codec deletions:** `PackedInterval`, `Interval`, `unpackInterval`,
`packInterval`, `intervalPackCategory`; the visibility and cascade blocks;
`kFineAccumulationRate`/`fineAccumulationWeight`; `lastTraceFrame`;
`traceNativeCellDDA`; `receiveOnlyCell` (its lighting-lab consumer moves to the
new role/medium assertions); `resolvedCellOccupied` after P2.

**Pass deletions:** `EWorldLightingTransport` and its domain;
`WorldLightingFrame::m_transport`; the transport/cascade/fine program and root
arrays; `m_cascades`, `m_held_jump`,
`ProjectionStatusSlot::m_visibility`/`m_jump`; `ensureCascadeResources_`,
`encodeCascades_`, `encodeFine_`, `encodeAcceleration_`,
`preflightScalarPilot_` (see merge gate), the three RC module loads in
`initialize`, `acceptedHrcBins_`/`candidateHrcBins_`/`publishedHrcBins_`,
`cascadeIntervalsForTest`, `acceleration*ForTest`, `sourceCellsForTest`'s HRC
exclusion, the transport branch and `operation_not_permitted` in `prepare`,
`ensureTransportResources_`'s branch.
**`m_source` stays through P0b**, because the HRC source stage still writes it
and the overlay still reads it; it is replaced by `m_hrc_medium` in P2, not
deleted here.
**Numeric status records stay 8 and records 4–7 stay active:** 4 = medium
(formerly source), 5 = trace/upsweep, 6 = sky/down, 7 = draw/filter
(`Transport.cpp:740-785`). Keep the `kNumericStageSource/Terminal/Cascade/Fine`
names and indices; do not repurpose or renumber them, and do not describe
records 5–7 as reserved.

**GridPass:** nothing world-light jump/visibility related exists to delete —
`g_visibility` at `GridPass.cpp:3904` is the **chunk GPU visibility** constant,
not RC acceleration; keep it. Keep `g_best_row`/`g_cell_fill` for the particle
prepare stage.

**Inventory beyond the pass** (all must be edited in the same coherent change):

* Settings, UI, `ColonyPanel` and `Game.DisplayExercise` are **fully migrated in
  P0a**; P0b touches no settings surface. What remains here is the code that
  consumed the transport enum and the RC-only test/doc surface.
* `App.Tests.cpp:109-111, 183-185` registrations.
* `game/colony/WorldGen.LightingLab.Tests.cpp:267-288` `receiveOnlyCell`
  consumer.
* **Memory ledger** (`App.WorldLighting.Codec.Tests.cpp:1880-1990`) recomputed
  for the actual shape: drop the per-slot visibility mask (172,032 B) and the
  R8 jump texture; state the CH pair as 2 × 8 MiB (not 32 MB), the 96 MiB
  octant planes, the interval pyramid, the accumulator and the new role
   (4 MiB) + medium (16 MiB) buffers. The ledger multiplies rounded per-plane
   allocation queries; production allocates a single combined buffer per
   family. Its total is a rounded accounting figure, not an exact backend
   footprint.
* **Preserve the shared tests** that were never RC-specific: source-input
  validation, numeric-status reporting, accepted-field rotation, angular-mean
  and codec round-trips move with the surviving code instead of being deleted
  with their old files.
* `game/codemap.md`, `assets/shaders/codemap.md`,
  `lib/engine/app/renderer/codemap.md`, root `codemap.md`, `docs/profiling.md`,
  and `scripts/profile_lighting.py` marker names (RC stage names).

**Coverage gate (entry names and leaf execution, not historical counts).**

The three HRC gate groups are currently registered but matched by **no** CTest
filter (`world_lighting_hrc_gate`, `_opacity_gate`, `_tagged_gate`; the codec
entry filters only `app/world_lighting_codec/`). They are not equivalent gates:

* `world_lighting_hrc_gate` (raw half-T weak slab) and
  `world_lighting_hrc_opacity_gate` (direct-opacity bright path) qualify codecs
  that were **rejected** for the production representation; their rounding
  cannot meet the production tolerance without weakening it. Keep them as
  explicit **negative controls / historical experiments**: registered, cheap and
  running, tolerances untouched, and annotated with why they are not the
  acceptance gate.
* The **must-pass signal-preservation leaf** is the production tagged codec
  (`world_lighting_hrc_tagged_gate`), which must preserve the scene-4 survivor
  through the real interval representation. Do not loosen its tolerance.

Concretely:

* extend the `world_lighting_codec` entry filter with
  `app/world_lighting_hrc_gate/,app/world_lighting_hrc_opacity_gate/,app/world_lighting_hrc_tagged_gate/`
  so all three actually execute, and add a `world_lighting_codec_gpu_validation`
  twin;
* replace the trace/cascade/fine CTest pairs with `world_lighting_scalar`
  (routine + `_gpu_validation`) after moving the HRC tests out of
  `App.WorldLighting.Cascade.Tests.cpp` into `App.WorldLighting.Scalar.Tests.cpp`;
* distinguish the two levels of verification: `ctest -N` lists **CTest
  entries**, not leaves inside an extended filter — verify entry names there,
  and verify leaf execution (including the tagged gate leaf) in the test log;
* replace surviving oracles' use of the deleted `packInterval` with a
  half-codec oracle built from `encodeDistance`/`decodeDistance` and the
  `packHalf`/`unpackHalf` pair, so the float reference does not depend on the
  removed interval codec.

**Windows smoke, early.** Immediately after the guard deletion and the first
green Linux build, run one HRC GPU test plus an app launch on Windows/D3D12 and
record the result. The full Windows gate stays at the end.

**Merge gate for P0b:** required leaf manifest green on Linux; `rg` over active
code, registrations, staging and live docs shows no `radiance_cascades`,
`g_cascades`, or reference to the deleted shader files (historical plans and
capture fixtures may still name RC); the app launches with overlays working.

---

## P1 — CH sampling and the halo regression

`assets/shaders/grid_tiles.slang`: `sampleFineCH` and `fineTapWeight`.

1. **Restore normalisation** (deleted by `20c8b29e`). Accumulate `weight_sum`;
   divide all nine coefficients by it. **Bit-identical bypass:** when no tap was
   rejected, return the original accumulation unchanged — the FP32 weights need
   not sum to exactly 1 and interiors must stay bit-identical. Only divide when
   at least one tap was rejected.
2. **All-taps-rejected fallback:** return the **containing** probe,
   `g_fine_ch[clamp(int2(floor(native_cell * 0.5)), 0, 511)]` — not `base`
   (the lower bilinear tap) and not a constant. A genuinely black field stays
   black.
3. **Sink predicate is component-wise:** a cell is a sink when
   `all(sigma >= kBridgeTapSinkDepth)` with `kBridgeTapSinkDepth = 8.0` per
   native cell (§0.4), so a red-absorbing glass cell is not a light-tight wall.
4. **Do not preclassify the 54 opaque-base rows.** P1 lands before P2, so its
   temporary predicate is `role != empty && transport ∈ {opaque, unavailable}
   && !form` — only `bedrock`/`masonry` in the shipped pack. **Empty cells are
   excluded explicitly**: material 0 must never be a sink even if a stale
   transport word says so. P2 replaces the predicate with the medium σ in one
   line; the two versions must agree on a content fixture (test).
5. **Reject only across sinks**, never across a medium boundary; keep the
   receiver-side rule (a non-sink receiver loses a block containing a sink; a
   sink receiver keeps its taps).
6. **Call sites:** `shadeGridReactive` passes the receiver's sink flag; the
   particle composite keeps an explicit unmasked call (document why: particle
   shading samples its own reconstructed field, not a terrain receiver), with a
   test that a sink wall does not mute a particle's probe.

Accepted: interiors bit-identical to the pre-P1 build; boundary has no local
luminance minimum; a 1-cell strip is non-black; edge ≤ 2 cells.

---

## P2 — Explicit role, medium record, stop policy, precomputed bounce

**Superseding bounce ruling:** dense cells (all three per-cell σ channels
reach the 8.0 sink depth, or malformed optics are opaque) publish zero scatter.
The scene-0 trace gathers the prior accepted CH at the incident cell and
projects onto the hit face; fixture scenes retain their existing opaque-only
path. An isotropic cell order cannot encode the separate faces of a light-tight
wall. True transmissive cells keep the single order `fill × albedo × priorDC`
from the bilinearly sampled cell-local field, as specified in §0.5.

**Acceptance:** the fully spanning baffle touches the enclosure at both ends
and has no indirect path. The old 8.40% occluded/lit reading was leakage from
the open-neighbour average. The directional gather reduced it to 1.23% after
eight frames on Linux/Vulkan; probe straddling is a plausible cause of the
residual (gate: ≤2%). The open room isolates the wall return:
with the same emitter and frame count the white/black ratio rose from 1.253×
to 2.784× (gate: ≥2.0×). The sealed occluded sample is exactly zero at cold
start and on every black-wall frame. Dense and exterior-wall scatter stay
zero while the lit transmissive cell publishes nonzero scatter.

**Original P2 defect:** `hrcFilterCells` produced `g_hrc_result`, but `hrcBridgeCH`
reads the unfiltered draw octants, so the intended smoothing never reaches
published CH. Routing it is not a buffer substitution: the bridge consumes
eight sectors and would require a per-sector smoothing design. No change to
the accepted bounce model is implied.

The active display follow-up applies the cross to each raw octant plane and
projects the separate filtered sectors only into display CH. Feedback still
projects the original raw octants; dense exposed-face incident fill is unchanged.
See the [frozen-pose comparison](../evidence/2026-11-26-ch-temporal-model/README.md#per-sector-display-filter).

### P2.1 Shaders

`world_lighting_codec.slang`: keep `particleTerrainVisual` for projection;
delete `resolvedCellOccupied`. Add `HrcMediumRecord` and the role constants.

`world_lighting_projection.slang`: add
`RWStructuredBuffer<uint> g_cell_role_out;` bound on the resolve entry only;
`resolveCells` writes the role; no clear; `projectionCandidate` classifies
`receiveOnly` from `particleTerrainVisual(baseRow)`. Keep the live substituted
form decision: two particles compete with the optics they actually present,
so an authored translucent override is receive-only unless emissive. This
key does not classify the role; resolve publishes it separately.

`world_lighting_hrc.slang`: keep `HrcOptics`, the six fixture scenes and
the entry-normal tracking in `hrcSegment`; the medium stage writes
`RWStructuredBuffer<HrcMediumRecord> g_hrc_medium_out`; declare
`StructuredBuffer<HrcMediumRecord> g_hrc_medium` for the trace and draw entries;
`hrcIntegrate` decodes the medium and carries the entry normal for directional
feedback before calling `integrateCell`. The filter remains medium-free;
add nothing that reads the medium on entries 2–4, 6–7. The bridge
may additionally low-pass `sin4` (§P2.4).

`world_lighting_hrc_interval.slang`: `integrateCell(sigma, source, length)` per
§0.4; the old four-argument calls in `world_lighting_hrc_tagged_gate.slang` and
the opacity gate are updated with it.

`grid_tiles.slang`: `g_cell_role` replaces `g_best_row` in
`terrainExcludesDensity` and base retirement. Grid sink testing uses authored
extinction × cell size, not the published medium. For example, `24/m` at
1/3 m has authored depth 8 and is a grid sink; HRC intentionally jitters and
packs before its classification, so authored-depth agreement is the contract,
not identical classifications on individual threshold cells.

`grid_background_coverage.slang`: `backgroundCellCovered` reads `g_cell_role`
under `kGridFrameHasCellRoles`.

### P2.2 Publication and binding sequence (exact order)

1. `encodeProjection_` (`App.Renderer.WorldLightingPass.Projection.cpp`):
   add `m_cell_role` to the UAV state set (76-80); bind `g_cell_role` on the
   resolve entry (103-110); after the last dispatch set
   `m_cell_role` → `ShaderResource`. No clear.
2. `encodeScalar_`: first dispatch is `hrcSource`; it writes the 16-byte
   medium record and the separate RGB9E5 intrinsic source cache. Immediately
   after it, transition both buffers to SRV. Only trace and draw bind the
   medium's read declaration.
3. **Only the trace and draw entries consume `g_hrc_medium`.** Upsweep, sky,
   down, accumulate and the guard-free filter do not declare it, and none of
   them declare resolved/role/palette/source-materials/fill. The bridge binds
   its own three buffers.
4. **Required-binding manifest per entry.** Enumerated from the call graphs, not
   from the current permissive lambda:

   | entry | required bindings |
   |---|---|
   | 0 `hrcSource` | resolved, role, fill, winner, visuals, source materials, thermal, prior CH, `g_hrc_medium_out` and `g_hrc_source` (UAV), stage, numeric status |
   | 1 `hrcTrace` | `g_hrc_medium`, resolved, fill, winner, source materials, prior CH, intervals, stage |
   | 2 `hrcUpsweep` | intervals, stage |
   | 3 `hrcSky` | intervals, `g_hrc_r_out`, cones, stage, numeric status |
   | 4 `hrcDown` | intervals, `g_hrc_r_in`, `g_hrc_r_out`, cones, stage, numeric status |
   | 5 `hrcDrawCells` | `g_hrc_medium`, resolved, fill, winner, source materials, prior CH, `g_hrc_r_in`, cones, accumulator (UAV), octants (UAV), stage, numeric status |
   | 6 `hrcAccumulate` | accumulator (UAV), stage, numeric status |
   | 7 `hrcFilterCells` | accumulator, result (UAV), stage, numeric status |
   | bridge | `g_hrc_bridge_octants`, `g_hrc_ch_out`, stage |

   **Numeric status is required wherever the entry can report a failure**
   (source, sky, down, draw, accumulate, filter); trace and upsweep use
   clamping/trusted encoders and do not report. **There
   is no timing cursor** — timing is a query pool written by the encoder, not a
   shader binding. The bind step requires a cursor and buffer for each listed
   name; unused module globals can still appear in Slang reflection and are
   not bound on unrelated roots.
5. **Access declarations follow the entry.** The module declares the medium
   once as `RWStructuredBuffer` (write root, entry 0) and once as
    `StructuredBuffer` (entries 1 and 5), both backed by
   `m_hrc_medium`; role likewise (`g_cell_role_out` in projection,
   `g_cell_role` in every reader). A state transition cannot change a shader
   declaration's access type, so this split is mandatory on both backends; a
   view pair is added only if the D3D12 smoke requires distinct descriptors.
6. **Numeric status:** records 4–7 stay as in §P0b; the medium stage reports
   invalid/range on all three packed words; `sigmaCell` is capped before
   packing (never overflow-to-vacuum).
7. **Cell size:** `prepare` validates `std::isfinite(frame.m_cell_size_m) and
   frame.m_cell_size_m > 0` (invalid_argument) before encoding.
8. **Host surface:** `m_hrc_medium` (16 MiB) and `m_cell_role` (4 MiB)
   complement the retained `m_source` (4 MiB, used by inspection/readback).
   The test seams expose the medium and source separately.

### P2.3 Ownership readers, availability, fallbacks

Readers and their new input:

| reader | input | reason |
|---|---|---|
| `terrainExcludesDensity` (splat/filter/composite) | `g_cell_role` | presentation retirement from the transport publication |
| `grid_background_coverage.slang::backgroundCellCovered` | `g_cell_role` | same |
| particle surface occlusion/composite | `g_cell_role` | same |
| `grid_particle_prepare.slang::particleCellMotion` and tangent | **keeps** `g_best_row` + `g_cell_fill` | needs the winning row index and Q16 fill |
| HRC medium stage | `g_cell_role` | transport role |
| overlays | `g_cell_role` | inspection |

Availability is split, and the distinction is named in the API:

* `hasResolvedStorage()` — buffers exist;
* `hasPublishedCells()` — resolved + accepted CH (today's meaning, used to
  decide whether the terrain binds a publication);
* `hasMediumStorage()` / `mediumPublished()` — medium + role exist / this
  attempt is armed or held;
* `winnerGridsAvailable()` (today's `ownershipAvailable`) and
  `rolesAvailable()` — the same armed-or-held predicate for the respective
  publication.

**Inspection admission is a different rule and keeps its own predicate.** The
C-stage overlay reads a *submitted* matching attempt (or the held publication)
after `notifySubmitted` has cleared `m_armed`; it keeps `inspectionAvailable()`
and the `notifyReadSubmitted` reader fence. Reusing `rolesAvailable()` /
`mediumPublished()` as the overlay's only admission check would reject the
normal post-submit frame, so the two rules stay separate and are tested
independently.

Fallbacks: the 16-word zero buffer is kept **only** for bindings whose reads are
gated by the corresponding frame bit. `kGridFrameHasCellRoles` and
`kGridFrameHasCellMedium` are set from the real binding outcome; every shader
read is behind its bit, so a fixture with resolved+CH but no medium/role never
indexes the fallback. Fixtures that need presentation retirement upload a
role buffer through a new `setCellRolesForTest` (same mechanism as
`setParticleOwnershipForTest`).

Lifecycle tests: fresh world, held publication, discarded/unsubmitted attempt,
fixture-only (resolved+CH, no medium/role), and replaced world (new
generation). Each asserts the bits, the bound buffers, and that no shader read
can index a fallback.

### P2.4 Filter and bridge

* `hrcFilter` is a **4:1:1:1:1 weighted average** (centre weight 1, each
  neighbour 0.25 — written as 4:1:1:1:1 after multiplying through; the code
  divides by the admitted weight sum), not an arithmetic mean. Only the
  material/σ guard is removed; the kernel and the border behaviour (missing
  neighbour contributes no weight) stay. The test compares against the weighted
  formula `(4·centre + Σ valid neighbours)/(4 + #valid)` with the code's actual
  weights, not a five-sample mean.
* The bridge reads the **unfiltered** octant planes (`m_hrc_octants`), so no
  filter change is visible in the published CH; validate the filter through the
  scalar buffer and the CH through a `PackedCH` readback.
* `sin4` zeroing is an intentional low-pass: at sector centres `cos(4θ)=0` but
  `sin(4θ)=±1`, so alternating sectors carry a representable Nyquist component.
  Keep the zeroing only with tests: (a) an alternating-sector fixture produces
  a DC-only field with the same DC; (b) a directional fixture's DC is unchanged;
  (c) an unfiltered-octant fixture shows the 4th-order removal.

### P2.5 Sub-steps and their honest deltas

1. Role publication + presentation-reader migration (bit-identical on the
   shipped pack; winner classification changes only for adversarial mixed
   form/base candidates, which is why that fixture is added in P2).
2. Medium record + medium stage + trace/draw switch. Allowed deltas: **glass /
   `lab_glass`-class rows** (authored absorbing, previously vacuum to transport);
   **RGB9E5 σ quantization** (≤0.2 % per channel); **per-cell σ jitter**
   (`kHrcSigmaCellJitter`, ±17.5 % at 1/3 m, deterministic); and **finite-depth
   walls** — `bedrock`/`masonry` stop being exact hits and transmit at partial
   chords (§0.4). No other row's σ changes.
3. `integrateCell` caps: the traversal result is unchanged (termination stays
   exact zero); the only delta is the representability cap on out-of-range
   authored σ, which no shipped row reaches.
4. Scatter feedback follows the superseding P2 ruling above: dense cells
   gather per hit face, and only transmissive media publish scatter. Feedback
   develops over **four-quadrant cycles** from a cold black prior.
5. Filter guard removal + `sin4` low-pass: the scalar field now blends across
   material boundaries (scalar delta only), and the published CH loses its
   spurious 4th-order term, which is **visible in AC shading** even though the
   scalar field is unaffected.

No blanket bit-identity is claimed for the whole increment; each sub-step's
delta is scoped above and the frozen A/B tolerates exactly that list.

---

## P3 — Content retune (content only; no shader in this increment)

The per-cell jitter is a **model** property and ships in P2
(`kHrcSigmaCellJitter`, applied as
`sigmaCell *= 1 + jitter * (hash(index) - 0.5)` after the cohort multiplier and
before the `kHrcMaxStoredSigmaPerCell` cap). P3 is then content-only and
reversible by reverting the TOMLs.

* **Population and cohorts.** The 54 diggable form rows and six base particle
  forms are retuned in three
  named, checked-in cohorts (membership in a TOML-side table, not inferred):
  **L** lab/fixture and light minerals (`lab_*`, `showcase_*`, `salt`, `gypsum`,
  `anhydrite`, `aluminum`, `sulfur`); **M** soils and porous/ordinary rock
  (`dirt`, `clay`, `shale`, `chalk`, `pumice`, `tuff`, `sandstone`, `limestone`,
  `dolomite`, `breccia`, `conglomerate`, `laterite`, `slime`, `algae`, `coal`,
  `obsidian`, `basalt`, `rust`, `gneiss`, `granite`, `iron`, `copper`,
  `wolframite`, …); **H** ore/metal/crystal (`*_ore`, `ruby`, `emerald`,
  `fluorite`, `azurite`, `autunite`, `phosphorite`, `uranium_ore`).
  `bedrock`/`masonry` are authored `64/m` **sinks** and are excluded from every
  band and from the spread statistic — including them would make the spread
  test trivial. `lab_glass` and the vacuum gases are excluded as zero media.
* **Multiply opacity, not extinction.** Use `p = 1 − exp(−σ/3)` at the nominal
  1/3 m cell, `p' = m · p`, then derive `σ' = −3 ln(1 − p')`, with
  `m ∈ [1.30, 1.65]` per cohort (L 1.30, M 1.45–1.55, H 1.60–1.65). Low-σ rows
  stay low: before retuning, `lab_wall` had σ = 0.234839 → p ≈ 0.075.
  Absolute bands below are **derived from** the relative uplift and exist only to
  catch authoring mistakes; they are not a universal floor.
* **Measured bands.** Compute opacity from each shipped rounded σ with
  `−expm1(−σ/3)`: L (23 rows) spans 0.097882–0.268927, M (28) 0.207250–0.331306,
  H (9) 0.290231–0.343808. `lab_emitter` is the minimum at 0.309031/m and
  `azurite` the maximum at 1.263904/m (4.089894×). The original L/M upper
  estimates of 0.16/0.28 cannot hold with immutable inputs and these cohorts:
  `showcase_violet_sculpture` reaches 0.268927 at the fixed L multiplier,
  and `coal` reaches 0.320262 even at the minimum M multiplier of 1.45.
  Do not silently clamp opacity or change the authored inputs to meet estimates.
* **Statistic and RGB.** `p_cell = 1 − exp(−σ_r/3)`; spread
  `max σ_r / min σ_r` over the non-sink population; every retuned row stays
  achromatic (`σ_r = σ_g = σ_b`, asserted).
* **Jitter (runtime, P2).** `kHrcSigmaCellJitter = 0.35` (±17.5 %),
  `sigmaCell *= 1 + jitter·(hash(index) − 0.5)` after the cohort multiplier and
  before the `kHrcMaxStoredSigmaPerCell` cap. **Eligible rows:** every non-sink
  medium with σ > 0 after retune; vacuum and the `64/m` sinks are excluded
  (deterministic, no per-run state). The hash mean is 0.5, so a jittered row's
  mean σ is within 0.5 % of its unjittered value (test).
* **Order of operations:** authored alpha/texture statistics → baseline
  coverage (`p`) → cohort opacity multiplier → invert Beer–Lambert to `σ'` →
  write. Reject `p'` outside `[0,1)` rather than silently capping it. Jitter
  is a runtime model term, not written.
* **Explicit migration cohort and idempotence.** The script writes only rows in
  `RETUNE_COHORT` (the 60 form rows plus `bedrock`/`masonry`) and never touches
  authored liquids, vacuum gases, `glass`, `lab_glass` or `ice`. Branch on
  `representation`/`diggable`, not on the current `transport.model`, and derive
  from immutable authored inputs (`color_rgba` base alpha, texture statistics).
  Recompute already-converted absorbing cohort rows in both branches; a
  **second run must produce no diff**. Alpha is capped in the baseline
  formula, so writing the same cap to a base particle form cannot change its
  future result.
* `bedrock`/`masonry` are authored `[appearance.transport] model = "absorbing",
  sigma = 64.0` (content). `glass`, `lab_glass`, `ice` keep their authored
  clarity (chosen, not asked).
* Validation: the script prints per row `p`, `p'`, `m`, cohort, `T_1m`, `T_5m`;
  a content test asserts the per-cohort extrema, the population ratio ≥ 4×,
  achromatic σ, and that no document outside `RETUNE_COHORT` changed; the
  `sigma` overlay for the visual.

---

## P4 — CH anisotropy (bounded)

> **Superseded.** The accepted shading rewrite in
> [`2026-11-25-p4-shading-rewrite.md`](2026-11-25-p4-shading-rewrite.md) replaces
> this section: it keeps the bounded CH anisotropy below and adds the PBR
> terrain inputs (AO, mean-normalized roughness, fake-perspective height), the
> reconstructed-rate texture footprint, the palette/pack wiring and the
> acceptance gates. Implement the rewrite, not this section.

1. **Scope the normal gain to diffuse terrain evaluation only.** A local
   `float3 shadow_normal = normalize(float3(normal.xy * kShadingNormalXYGain,
   normal.z))` is passed to `diffuseIrradiance`; `NoV`, Fresnel, the specular
   lobe and `liquidSurfaceResponse` keep the unmodified normal. `kShadingNormalXYGain
   = 1.6`.
2. **Bound the AC term; do not claim mean preservation.**
   `E = pi * max(0, mean + clamp(gain * |n_xy| * sum, -mean, kAcCap * mean))`
   with `kDiffuseDirectionalGain = 2.0`, `kAcCap = 2.0`. Clipping a zero-mean AC
   signal to `[-mean, 2·mean]` need not leave it zero-mean, so the clamp is an
   **energy bound, not a conservation law**. Acceptance instead:
   (a) **exact DC** — for `normal = +Z` and for a uniform (AC-free) field,
   `E == π·mean` exactly, because the AC term is exactly zero;
   (b) on directional fixtures, measure the four-direction (±X, ±Y) angular mean
   and the region mean of indirect luminance: drift ≤ ±5 % angular and ≤ ±2 %
   region, tolerances declared before capture.
   The earlier universal "±X/±Y equals `π·mean` within 1e-6" is withdrawn.
3. **Measurement is not the overlay.** `ch_ac` displays the *unchanged field*
   (RGB magnitude of the first four orders; no direction tick when the first
   harmonic is zero), so it cannot show the gain. Add a test-only shading probe
   that evaluates `diffuseIrradiance` with `+Z`, `±X`, `±Y` and reports all five
   values, plus the specular term for the same normals. Because the normal gain
   is scoped to diffuse only, the **specular/NoV path must be bit-identical** to
   the pre-P4 build (assert); the diffuse probe reports std-dev across a uniform
   region, the region mean drift, and no negative channel.
4. No second CH field; no per-material ABI field (deferred).

---

## P5 — Overlay architecture

P5 ships a domain with no dead entries:
`off=0, probes=1, source=2, scatter=3, transport=4, sigma=5, ownership=6,
occupancy=7, ch_ac=8`. P6 **appends** `radiance=9` in the same commit as its
shader branch and its UI entry, so the mode never exists without a renderer and
no earlier numeric value is renumbered. Any future insertion likewise registers
the enum, the shader constants and the UI entry together.

| mode | data | rendering |
|---|---|---|
| `probes` | interpolated `angularMean` + lattice | unchanged |
| `source` | `m_emission` | inspection curve |
| `scatter` | `m_scatter` | inspection curve |
| `transport` | `m_sigma` class (0 / < sink / ≥ sink) | 3 colours + UI legend |
| `sigma` | `m_sigma` | inspection curve |
| `ownership` | `g_cell_role` | black / white / cyan |
| `occupancy` | resolved + base visual | unchanged |
| `ch_ac` | field AC magnitude | heat colour |

(P6 adds `radiance`, rendered by §P6.)

Evidence dependency: P2 validates through buffer readbacks and the test probe,
not through `ownership`; P4 validates through its shading probe, not through
`ch_ac`. The overlay increment therefore never gates an earlier one.

Production CLI captures and per-mode pixel thresholds are recorded in the
[Vulkan qualification record](2026-11-25-p5-vulkan-qualification.md).

---

## P6 — Radiance circles (`radiance`)

* **Source:** evaluate the displayed probe's accepted fine CH directly, without
  interpolation or a material filter. For each pixel and candidate probe use
  `dir = normalize(native - centre)`, `theta = atan2(dir.y, dir.x)` in native
  +Y-up coordinates, and `L(p,theta) = C0(p)/sqrt(2*pi) +
  sum_m (Cc_m(p)*cos(m*theta) + Cs_m(p)*sin(m*theta))/sqrt(pi)` for orders
  1–4. At the exact centre, use DC only (no in-plane direction). Like
  `debugIndirectCascade` and `debugIndirectSuperSampling` in `docs/oni_v22.slang`,
  each ring is an angular slice, not an angular mean.
* **Tonemap:** retain per channel `r = clamp(x,0,65504)/(1+clamp(x,0,65504))`
  rather than AGX. The independent monotonic mapping keeps the existing radius
  calibration and channel/tie semantics; AGX is not needed to recover direction.
* **Radius and stroke:** `R_c = kCircleMin + (kCircleMax - kCircleMin) * r_c`,
  `kCircleMin = 0.05`, `kCircleMax = 0.80` native cells. The stroke is specified
  **in pixels first**: half-width `kCircleHalfWidthPixels = 0.75` (a 1.5 px
  stroke) converted to world units with the scalar footprint, then clamped to
  `kCircleMaxHalfWidthCells = 0.10`; i.e. `half = min(0.75 * footprint, 0.10)`,
  so the outer edge is `<= 0.90 < 1.0` and no ring crosses its Voronoi boundary
  at any zoom.
* **Zero/tie:** a zero channel draws no ring; all three zero draws nothing
  (background only). Coincident channel masks (radii within the stroke) combine
  and are coloured by the set: R+G → yellow, G+B → cyan, R+B → magenta,
  R+G+B → white; a single channel keeps its own colour. (A single "neutral
  white" for every tie would hide a two-channel tie.)
* **Layout:** probe `p` covers native cells `2p..2p+1`, centre `2p+1`, spacing
  2 cells.
* **Path:** full-screen SDF; `fine = native*0.5 - 0.5`, `base = floor(fine)`;
  test the 3×3 probes around `base`, skipping probes outside `[0,511]²`; per
  probe/channel `d = |length(native-centre) - R_c|`; the smallest `d` under the
  half-width wins, so crossings read correctly.
* **Sink muting:** a probe is muted to 50 % only when **all four** cells of its
  block are sinks; mixed blocks draw normally.
* **Antialiasing:** a scalar footprint `max(fwidth(native.x), fwidth(native.y))`
  for both stroke width and lattice; fade rings **and** lattice with
  `smoothstep(3, 6, spacing_px)` so a zoomed-out view degrades to the lattice.
* **sRGB:** keep the existing single target conversion (`m_encode_srgb`); no
  per-ring encoding.

Acceptance: a synthetic directional CH field must draw different radii on
opposite sides of the *same* probe, matching the analytic radii within one
diagonal pixel at 128 px/native cell. The fixture has directional intensities
`2` and `0.5`, giving radii `0.55` and `0.30` (ratio must exceed `1.70`);
the uniform control draws equal radii. Separately, GPU readback from
`hrcBridgeCH` must match the analytic C0 and orders 1–3 of a one-sided 45°
sector within shared-packing tolerances; both order-4 coefficients remain zero
under the existing Nyquist policy. Uniform and alternating-sector inputs have
no resolvable AC above FP32 cancellation noise.

Keep the existing checks: known DC ⇒ ring at the computed radius, neighbour
radius dark; `L_r > L_g > L_b` ⇒ ordered radii; equal channels ⇒ one white ring;
a two-channel tie ⇒ its pair colour (e.g. R=G ⇒ yellow); zero channels draw
nothing; a 2×2 block maps to exactly one probe; three sinks do not mute and four
sinks mute to 50%; world corners and two zoom levels render; rings and lattice
fade; readback proves inspection does not mutate published state.

---

## Test plan

**Unit / CPU**

1. `HrcMediumRecord` size/offsets; reflected stride 12 in `world_lighting_hrc`,
   `world_lighting_inspect`, `grid_tiles`.
2. Role: terrain with a stale winner → 1; particle → 2; empty → 0; no clear
   dispatch; resolve overwrites poison.
3. **Truth table** (one probe, eight rows of §0.2): equal σ for both non-empty
   roles of a form row; base σ for absorbing-without-form; 64/m for
   opaque/unavailable without form; vacuum+form and unavailable+form covered;
   `lab_glass` σ=0 → vacuum; `sigmaCell` capped before packing
   (representability, not opacity); all three words poison→empty;
   emission/scatter overflow records a range failure.
4. `integrateCell` and packing: `x = 0.01` series to 1e-7; `x = 40` returns
   `T = exp(-32)` in FP32 (**nonzero**) and packs to 0; zero length → `T = 1`;
   the `64/m` chord matrix (full, half, short grazing, long chord,
   channel-selective) with the asserted monotonicity that `T` increases as the
   chord shortens; **scene-4 survivor** `0.03125`; and a **packing-threshold
   pair** with a bright source `L = 65408` — `T = 2^-24` stores as `2^-24` and
   keeps the composed radiance `0.0039`, while `T = 2^-25` stores as `0` (the
   radiance of that interval is still composed in float and packed, but any
   farther interval is suppressed by the stored zero). The assertion is on both
   the stored T and the published radiance, not on one alone.
5. Feedback: transmissive `m_scatter` is the asymptote, so the integrator applies
   `(1-T)` only once for either a full or fractional chord. A cold black prior
   produces zero feedback. Dense cells publish zero `m_scatter` and route the
   return through the incident face. Writer and tracer classify the same
   decoded depth.
6. CH sampling: two-material boundary DC equals the local average (fails on
   HEAD); sink renormalisation; containing-probe fallback non-black; genuinely
   black stays black; interiors bit-identical (no-rejection bypass).
7. Filter 4:1:1:1:1 weighted formula and border renormalization; bridge `sin4`
   alternating-sector and DC-conservation tests.
8. Config: old overlay with `transport` + `cascade` + `diagnostic=jump|cascade`
   loads, normalises, saves, reloads with no diff; an unrelated unknown key
   still fails; a CLI `diagnostic=jump` still fails.
9. HRC gate tests retain the existing scene 1–6 fixtures; the production
   dense-cell gather must not change the fixture optics or the scene-4 survivor.

**GPU / behavioural**

10. **Frozen A/B** against the archived baseline: same seed, camera, sky hour,
    exposure and resolution; capture cold full solve and a warm state after a
    **complete four-quadrant cycle**; read back the scalar field **and**
    `PackedCH` plus linear image regions; tolerances declared before capture
    (absolute near black, relative elsewhere); allowed deltas enumerated —
    glass/`lab_glass` class, RGB9E5 σ quantization, per-cell jitter, finite-depth
    walls (`bedrock`/`masonry` transmit at partial chords), the restored scatter,
    scalar filtering across material boundaries, the removed `sin4` term visible
    in AC shading, and winner classification for the adversarial fixture only.
11. **Adversarial fixtures:** mixed form/base candidates where the class bit
    changes the winner; zero/partial/full fill; black/bright prior; cold and
    repeated warm solves across a sealed one-cell wall; a bright emitter behind
    low transmission; coloured sinks; all four CH borders; the preserved
    uncommitted solid support/diagonal-quad and mixed-label thermal-alpha seam
    tests.
12. **Halo transect** across a wall. The phase-end
    `world_lighting_scalar_model_gpu_validation` entry gates the authored and
    packed sink thresholds (including malformed σ), sealed-baffle leakage and
    open-room return (§P2), and finite transmissive feedback with peak growth
    ≤ 1.10× between frames 8 and 16 after the cold seed.
13. **Overlay smoke:** controlled nonzero asymmetric field at two zoom levels,
    opposite-direction radii and a uniform control (§P6), unequal/equal/zero
    channels, world corners, each mode distinct, readback proves no mutation;
    a cold black field legitimately renders blank.
14. **Lifecycle:** fresh / held / discarded / fixture-only / replaced world
    (§P2.3).

**Performance**

* 25 timestamp pairs / 50 queries, 9 reported groups — not 34.
* Same-backend paired captures via `scripts/profile_lighting.py capture --tool
  <systems|graphics> --exe <app> --output <dir>` with the app's
  `--profile-workload=frozen`; six order-balanced pairs; A/A noise measured;
  frame and pass medians with spread; non-regression tolerance stated before
  capture.
* Timestamps bracket compute passes on the encoder; they do not measure DRAM.
  Use the vendor counters where available; on D3D12 the Nsight Graphics adapter
  is Vulkan-only (`Game.ProfileCapture.cpp:327-341`) — report the counter gate
  as unmet rather than guessing.
* The historical ~0.5 ms gather figure is from a different build; do not use it
  as an acceptance bound.

---

## Risks and rollback

| step | risk | rollback |
|---|---|---|
| P0a | settings/UI/exercise churn | one coherent commit; revert it whole |
| P0b | large deletion; coverage gaps | revert P0b as a coherent buildable change, not its last file group; archive first |
| P1 | none for interiors (bypass) | revert |
| P2 | medium ABI, role publication, bindings | P2.5 sub-steps 1–5 as separate commits; scatter is its own commit |
| P3 | art regressions | content-only revert (all shader behavior is in P2) |
| P4 | painted normal maps | compile-time constants; revert or set gains to 1.0 |
| P6 | low-zoom noise | fade rule; revert the mode |

---

## Windows/D3D12 merge gate (preserved, corrected)

RC removal makes HRC the only transport, so HRC must be validated on the other
supported host before merge.

`preflightScalarPilot_` (`App.Renderer.WorldLightingPass.Transport.cpp:410-425`)
is an application admission guard introduced by pilot commit `3bad29ca` with no
capability reason: it rejects every non-Vulkan device. It is the only
device-type check in `lib/engine/app`. There is no Vulkan-specific shader
feature in the HRC module set, no native 16-bit-type dependency (all half
encoding is integer bit manipulation), no HRC-specific descriptor check
(`kHrcSharedBindingAllowanceBytes` is a test-ledger constant), and the shader
service already selects DXIL for D3D12 with `sm_6_6` and row-major matrices.
**P0b deletes the guard and its call site**; after that `grep getDeviceType`
over `lib/engine/app` must return nothing. The guard is also why the HRC suites
currently cannot pass on Windows (the first `prepare` returns
`operation_not_supported`).

Required on a Windows/D3D12 host at the final branch head:

| check | scope |
|---|---|
| routine | the full configured routine matrix, including the leaf manifest (`world_lighting_scalar`, `world_lighting_codec` with the production tagged gate as must-pass and the raw-half-T/direct-opacity groups as running negative controls, `world_lighting_projection`, `world_lighting_backend`, `world_lighting_material`, `world_lighting_settlement`) |
| GPU validation | the full configured GPU matrix with `PPR_TEST_GPU_VALIDATION=1` |
| app launch | HRC world, ≥ 100 frames, no `WorldLighting` error, no numeric-status failure, no device loss; `transport`/`sigma`/`radiance` overlays render |
| timestamps | per-stage values non-zero and ordered on D3D12 (pool created, not silently disabled) |
| capture | one frozen capture with available counters; if the Graphics adapter is unavailable on D3D12, report the counter gate unmet |

If no Windows host is available, the status is **"Windows/D3D12 validation
unrun"** — an unmet gate, explicitly reported — not a platform limitation and
not a justification to keep the guard or RC.

---

## P2 display follow-up: solid surfaces publish incident radiance

The visible fine CH is **incident radiance**. The material shader applies its
surface response and adds its own emission. Sampling the transport field at
a light-tight cell's centre therefore shaded non-emitting walls black: the
cell's interior has no light, even when rays illuminate its face. In this
2D view every occupied cell is a visible surface, including the cells several
steps into a solid block.

Using the same unjittered per-cell depth ≥ 8 rule as the raster receiver,
cache the offset to the nearest non-sink cell on the native grid. Seed and
compare against the last resolved sink mask; only a change runs the
jump-flood passes. An exposed dense cell takes the componentwise maximum of
the incident field at its open axial faces; a buried cell uses the nearest
exposed offset. The display bridge replaces each sink's transported sectors
with that incident value and zero transmission. Open cells retain their
transported sectors; the bridge still averages the four native cells of a
fine probe.

Transport still gathers at hit faces and scatters smoothly in transmissive
media. Its prior CH remains the unmodified sector projection: a bilinear
lookup centred in an open cell can still span dense cells, so feeding the
display values back would alter transport. Both CH outputs advance on the
same accepted submission. Reduced fixture scenes retain their original
projection.

## Open items

* P4–P6 are on hold pending the visual baseline.

## Go/no-go

**Go, starting with the baseline archive, then P0a.** Archive the dirty tree
(including untracked textures) *before* P0a, so every later A/B and rollback has
a baseline. P0a is then the exact first code increment: it removes
`m_cascade`/`m_transport` from the settings aggregate and all positional
constructors, normalises persisted overlays at
`config::resolve<WorldLightDisplaySettings>` (drop two keys, map two diagnostic
values to `off`, persisted layers only), updates the material inspection
fixtures and settlement stamp, de-cascades the inspection pass, and leaves the
tree green with no behavior change to the rendered scene.
