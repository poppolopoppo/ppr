# Particle void gate decision (Task 3B)

**Date:** 2026-12-12
**Status:** evidence record — not committed (uncommitted by design, per brief)
**Host:** Linux/Vulkan only. Windows/D3D12 unrun; this record does not establish it.

## Command

```text
ctest --test-dir out/build/clang-dev -V -R '^engine[.]tests[.]app[.]particle_coverage_harness$' --output-on-failure
```

Exit 0. The run's fixture dependency first ran
`engine.tests.app.particle_basin_void_diagnostic` (Passed, 297.55 s,
regenerating the 56 `.pprbasin` snapshots deterministically), then the harness
(Passed, 123.72 s). Full log captured during the run at
`/tmp/opencode/3B-harness.log` (336 family ROI lines parsed; counts below are
computed from that log, not copied from rounded summaries).

## Pinned capture conditions (Task 3A fix rounds 1-2)

- Entry: `renderParticleSurfaceLayer` (blend-disabled layer-replace) into the
  fixture's 4x RGBA16Float scene target, read back from the 1x resolve.
- Aggregation: footprint **sample 0 only**. The RHI cannot read MSAA colour
  samples individually (verified zeros), so in `particle_coverage` mode the
  shader writes sample 0's record scaled by four and zeroes the other samples;
  the hardware resolve average therefore reproduces sample 0's record exactly.
  This is a point sample, not a four-sample aggregate; production P1 averaging
  (`fragmentParticleSurfaceLayerSingle`) is not exercised.
- Scales: 512x512 crest-ROI slice (36 solver cells across, 14.22 px/cell,
  per-snapshot origin from the crest band, clamped) and 1280x720 full shell
  (96 cells across, 13.33 px/cell, origin 0,0). 720p is authoritative; 512
  must agree on the overlapping crest slice.
- Record: `(D/4, theta, source_bits, conic_inverse_scale)`; strict `D > theta`;
  `|D-theta| <= 0.002` counted separately (near_theta nonzero in 181 of 336
rows: interior 1/112, crest 83/112, exterior 97/112; 907 texels total).
- ROIs from the frozen rows on the solver-cell grid: interior = occupied,
  2-cell-eroded, wall-band excluded; crest = occupied, wall-band excluded,
  within 4 cells of the free surface or right wall, not interior. The Task 1
  shell terrain is not staged (fixture has no terrain-cell path); the 2-cell
  wall band is excluded analytically. Disabled rows excluded from occupancy.

## Gate quantities

Per family/scale/ROI over all 8 ticks (0..660): renderer =
`gt_none + gt_no_body` (D > theta with no visible fill); `gt_marker`,
`gt_occluded`, `gt_mixed` are 0 in every row of every family/scale/ROI
(exterior included) — see Ambiguity. Simulation = D <= theta samples inside
the ROI, read together with Task 1 enclosed-void topology (scheduled-snapshot
window maxima; per-tick persistent detached is 0 for every family).

### lab_water

| scale | ROI | gt_none+no_body max (sum) | D<=theta max (sum) | D>theta body total | samples max |
|---|---|---|---|---|---|
| 512x512 | interior | 0 (0) | 4 (4) | 56286 | 19465 |
| 512x512 | crest | 0 (0) | 592 (3525) | 32379 | 6279 |
| 1280x720 | interior | 0 (0) | 4 (4) | 158475 | 23440 |
| 1280x720 | crest | 0 (0) | 1142 (6947) | 60924 | 11378 |

Task 1 (scheduled-snapshot window maxima): void components=61, largest=1.5 cells^2, max_gap=3.0 cells, void_area=20.25 cells^2; per-tick transient_detached_max=3, persistent_detached_max=0.

### lab_sand

| scale | ROI | gt_none+no_body max (sum) | D<=theta max (sum) | D>theta body total | samples max |
|---|---|---|---|---|---|
| 512x512 | interior | 0 (0) | 0 (0) | 124061 | 19465 |
| 512x512 | crest | 0 (0) | 358 (1945) | 32178 | 4719 |
| 1280x720 | interior | 0 (0) | 0 (0) | 185123 | 23713 |
| 1280x720 | crest | 0 (0) | 515 (3152) | 46827 | 7131 |

Task 1 (scheduled-snapshot window maxima): void components=18, largest=1.0 cells^2, max_gap=1.0 cells, void_area=5.0 cells^2; per-tick transient_detached_max=0, persistent_detached_max=0.

### lab_magma

| scale | ROI | gt_none+no_body max (sum) | D<=theta max (sum) | D>theta body total | samples max |
|---|---|---|---|---|---|
| 512x512 | interior | 0 (0) | 0 (0) | 123473 | 19465 |
| 512x512 | crest | 0 (0) | 555 (2984) | 29046 | 4334 |
| 1280x720 | interior | 0 (0) | 0 (0) | 184162 | 23918 |
| 1280x720 | crest | 0 (0) | 838 (3986) | 42114 | 6598 |

Task 1 (scheduled-snapshot window maxima): void components=14, largest=0.5 cells^2, max_gap=1.0 cells, void_area=3.5 cells^2; per-tick transient_detached_max=0, persistent_detached_max=0.

### lab_clay

| scale | ROI | gt_none+no_body max (sum) | D<=theta max (sum) | D>theta body total | samples max |
|---|---|---|---|---|---|
| 512x512 | interior | 0 (0) | 0 (0) | 22220 | 12070 |
| 512x512 | crest | 0 (0) | 702 (2015) | 21750 | 3164 |
| 1280x720 | interior | 0 (0) | 0 (0) | 20146 | 10640 |
| 1280x720 | crest | 0 (0) | 524 (1550) | 19512 | 2809 |

Task 1 (scheduled-snapshot window maxima): void components=0, largest=0.0 cells^2, max_gap=0.0 cells, void_area=0.0 cells^2; per-tick transient_detached_max=0, persistent_detached_max=0.

### lab_snow

| scale | ROI | gt_none+no_body max (sum) | D<=theta max (sum) | D>theta body total | samples max |
|---|---|---|---|---|---|
| 512x512 | interior | 0 (0) | 0 (0) | 26707 | 12070 |
| 512x512 | crest | 0 (0) | 411 (1706) | 18601 | 2800 |
| 1280x720 | interior | 0 (0) | 0 (0) | 23913 | 10640 |
| 1280x720 | crest | 0 (0) | 406 (1545) | 16789 | 2591 |

Task 1 (scheduled-snapshot window maxima): void components=0, largest=0.0 cells^2, max_gap=0.0 cells, void_area=0.0 cells^2; per-tick transient_detached_max=0, persistent_detached_max=0.

### probe_pebbles_gravel

| scale | ROI | gt_none+no_body max (sum) | D<=theta max (sum) | D>theta body total | samples max |
|---|---|---|---|---|---|
| 512x512 | interior | 0 (0) | 0 (0) | 130803 | 19547 |
| 512x512 | crest | 0 (0) | 357 (1525) | 31916 | 4739 |
| 1280x720 | interior | 0 (0) | 0 (0) | 185810 | 23853 |
| 1280x720 | crest | 0 (0) | 530 (2571) | 45496 | 7011 |

Task 1 (scheduled-snapshot window maxima): void components=20, largest=1.25 cells^2, max_gap=1.0 cells, void_area=6.0 cells^2; per-tick transient_detached_max=0, persistent_detached_max=0.

### probe_pumice

| scale | ROI | gt_none+no_body max (sum) | D<=theta max (sum) | D>theta body total | samples max |
|---|---|---|---|---|---|
| 512x512 | interior | 0 (0) | 0 (0) | 55886 | 19465 |
| 512x512 | crest | 0 (0) | 647 (2319) | 26992 | 4048 |
| 1280x720 | interior | 0 (0) | 0 (0) | 64629 | 23440 |
| 1280x720 | crest | 0 (0) | 696 (3009) | 33040 | 4867 |

Task 1 (scheduled-snapshot window maxima): void components=0, largest=0.0 cells^2, max_gap=0.0 cells, void_area=0.0 cells^2; per-tick transient_detached_max=0, persistent_detached_max=0.
## Classification

**Renderer under-coverage at the pinned measurement: none, for every
family.** Bounded statement: at footprint sample 0 through the blend-disabled
layer-replace entry, at both harness pitches (14.22 px/cell at 512, 13.33 at
720p), Linux/Vulkan, there is no texel with `D > theta` and no body/marker
fill in the interior or crest ROIs — `gt_none + gt_no_body` is exactly 0 in
all 336 ROI lines (both scales zero-zero on the gate quantity; this is not a
texel-wise slice comparison, and absolute `D <= theta` counts differ with
framing). Wherever the filtered field exceeds theta inside the occupied
ROIs at sample 0, a body piece fills it. Task 4A is not selected on this
evidence. This does not exonerate the production P1 entry (see the residual
limitation below).

**Simulation voids: small enclosed voids recurring at scheduled snapshots
in water, sand, magma, pebbles** (individual component identity is
untracked). Task 1 topology (enclosed components not connected to the open
top) is nonzero for exactly those four: water (61 components max, largest
1.5 cells^2, max gap 3 cells, void area 20.25 cells^2), sand (18 / 1.0 / 1),
magma (14 / 0.5 / 1), pebbles/gravel (20 / 1.25 / 1, same sand law). Clay,
snow and pumice have zero enclosed voids at every scheduled tick — clean
for enclosed voids and the defined renderer gate (not "no crest falloff";
see Selected next task).

The harness interior `D <= theta` count is ~0 for all families except 4
texels (water, tick 120, both scales): the kernel closes sub-closure voids
at harness pitch and the 2-cell erosion excludes void neighbourhoods from
the interior ROI, so small enclosed voids do not appear as interior holes in
the render. That is a finding, not a contradiction: the 4B basis is the
Task 1 enclosed-void topology recurring at scheduled snapshots (individual
component identity is untracked; "persist" is not claimed). Persistent
detached is 0 everywhere (per-tick tracker); water transient detached max
is 3.

Crest `D <= theta` counts are **not** void evidence and the earlier
crest-growth reading is withdrawn. Split at 720p tick 660 (le_none/le_body):
water 949/193, sand 414/95, magma 439/118, pebbles 396/91 — but the clean
families are comparable: clay 510/14 (524 total), pumice 652/44 (696),
snow 128/18 (146). Crest progression is non-monotonic (snow 406 at tick 300
vs 146 at tick 660; magma 838 at tick 60 vs 557 at tick 660). Crest counts
mix free-surface falloff with disruption and do not discriminate void
families; the discriminating evidence is Task 1 enclosed topology.

## Selected next task

**Task 4B only (simulation).** No renderer fix (4A) is warranted by this
evidence: the bounded gate quantity above is identically zero at both
scales. Order: water first, then sand/pebbles (shared law, both verified).
Magma is explicitly in scope but deferred to the 4B closure-limit decision.
Clay/snow/pumice are clean only with respect to enclosed voids and the
defined renderer gate — they still show crest falloff (720p tick-660 crest
`D <= theta`: clay 524, snow 146, pumice 696), which is not the gate.

4B mechanism direction (recorded for 4B, not decided here): closure-limit /
no-op decision first — a precondition, since the rendered interior shows the
kernel already closes these sub-closure voids at harness pitch. The
volume-side candidate (B1) is the only evidence-mapped mechanism; pairwise
attraction (B2) is not selected on this evidence because persistent
detached is zero everywhere. If 4B's council judges the largest cavities
(<=1.5 cells^2) below the closure limit and acceptable, that no-op outcome
is recorded there — this gate selects the task and the evidence class.

## Ambiguity and limits

- `gt_marker = gt_occluded = gt_mixed = 0` identically: the marker never
  contributes at these pitches/samples-per-cell, and occlusion is never
  exercised because the shell terrain is not staged (the occluder depth is
  always clear). Wall-adjacent renderer behaviour is unmeasured by design
  (wall band excluded from ROIs).
- Decode is footprint sample 0 only (RHI limitation, see Pinned conditions);
  the other three MSAA samples are unmeasured. Synthetic gap scans validated
  sample 0 (monotone D crossing theta between 1.0- and 2.0-cell survivor
  distances, body -> none transition asserted per scale).
- Crest `D <= theta` counts mix natural free-surface falloff with real
  surface disruption and are not discriminating (clean families comparable);
  they are not used as the void measure. Split crest counts: `le_none` is
  the below-threshold/no-fill population (upstream sparsity);
  `le_body` is below-threshold density yet body-shaded in the band. The
  void evidence is Task 1's enclosed-component topology plus the interior
  counts.
- Production-P1 residual limitation (council ruling): this gate measures
  footprint sample 0, not the production P1 four-sample average, and the
  marker-rescue regime, occlusion, and wall band are unexamined residual
  risks — not exonerated. Mitigating bound: the P1 average is a superset of
  sample 0 (a sample-0-covered texel has at least as much average coverage;
  no mechanism makes sample 0 covered and the average uncovered), a visible
  hole shows as `le_none` upstream sparsity rather than a samples-1-3
  renderer defect, and production px/cell is matched at both pitches.
- Bit 4 (`no_body`) is not exercised (structurally unreachable for sample 0
  in the pinned entry; see Task 3A report). The gate quantity
  `D > theta AND NOT body_visible` is read from the cross-tab, not the bit.
- Windows/D3D12 unrun. Council gate for this classification was not
  dispatched (no-subagents constraint on this run); author classification
  only, pending council review.
