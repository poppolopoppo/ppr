# Particle voids, detached crests, and particle-surface coverage

**Date:** 2026-12-12  
**Status:** approved; implemented as a diagnostic/no-op outcome (see Step 2 record)  
**Scope:** main worktree, particle simulation and particle-surface rendering

## Intent

Remove persistent floating particles and interior holes from the Lighting Lab
particle basins without masking real air cavities or weakening the existing
stable-row, inventory, and rendering contracts.

The observed frame is the water basin after the wave reflects from the right
wall: a thin crest sheet detaches and floats above the bulk, and dark holes
appear inside the particle surface. The user confirms that transient ballistic
droplets are acceptable if they rejoin, and that holes occur for every particle
type, not only liquids. The target failure is therefore **persistent** detached
or isolated particles and **persistent** interior voids, not every splash frame.

## Evidence

- `liquid_dam_break_detachment_and_void_diagnostic` (main) baseline at tick 120:
  `detached=18/216`, `isolated=19`, `void_cells=218`, `max_gap=5`,
  `density min/mean/max=0.9423/0.9959/1.0577`.
- The first attempted fix, a grid-volume-gradient cohesion displacement, was
  reverted. Ungated: `detached=0`, `void_cells=65`, but `max_gap=11`. Gated and
  weaker: `detached=5`, `void_cells=208`, `max_gap=11`. The gradient is unsigned:
  it contracts a convex free surface but pulls fluid away from a concave air
  cavity, so it coarsens small holes into one large cavity.
- The diagnostic is not production-faithful. Lighting Lab uses
  `kBasinSubdivision=2` → 0.5-cell pitch / volume 0.25, K5, eight substeps, and
  roughly 660 ticks at 11 s; the diagnostic uses 1.0-cell pitch / volume 1.0,
  K2, 120 ticks, and analytic box walls instead of terrain contours.
- Its metrics are lattice-sensitive: at tick 0 a perfectly packed block reports
  `isolated=216`, `void_cells=51`, `max_gap=1`. `isolated` uses a 1.0-cell
  threshold against 1.0-cell rest pitch; `void_cells` probes at 0.5 cell against
  a 1.0-cell lattice.
- The renderer is a single-plane, normalized particle-density field with hard
  compact support (`R = 1.5259485 r`), a `5/28` threshold, two separable
  Gaussian filters, and a 2–4 content-pixel minimum-presence marker. A full
  pool test, `evolved_liquid_pool_has_no_interior_render_holes`, already keeps
  the deep interior closed. The field is not multi-layer: every particle is
  drawn on the same slab plane, so OIT/thickness has no second liquid layer to
  composite.
- Main already maps `clay → cohesive`, `snow/pumice → compacting`, and
  `pebbles/gravel → sand`; the claim in `assets/shaders/pbmpm/README.md` that
  clay/snow/pebbles are sand placeholders is stale. The cohesive/compacting
  laws exist and must be audited, not re-invented.

## Goals

1. Reproduce the Lighting Lab failure at production seeding, schedule, duration,
   and terrain contact for water and representative solid families.
2. Separate renderer under-coverage from a real particle void using measured
   field coverage, not screenshots.
3. Apply one targeted fix per observed failure class, in renderer-first order,
   with A/B evidence and no speculative heuristic pile.
4. Preserve stable particle rows/IDs, mass/volume, material laws, checkpoint
   contracts, and existing rendering tests.
5. Correct the stale solid-law documentation as part of the audit.

## Non-goals

- Do not add an air/gas phase for the lab basin.
- Do not add OIT, depth peeling, multi-layer liquid surfaces, or a screen-space
  hole-fill that invents water over air.
- Do not change particle row counts, stable IDs, checkpoint layout, or
  publication boundaries.
- Do not add split/merge/reseed in this step.
- Do not add new solid constitutive laws before the multi-phase evidence shows a
  law-specific defect.
- Do not add damping merely to force a rest state, and do not choose a render
  scale that hides scale-dependent holes.
- Do not use the `pbmpm-liquid-spacing` branch as the base; it carries unrelated
  material/PBR commits and uncommitted preset changes.

## Approaches considered

| Approach | Verdict |
|---|---|
| A. Evidence-first multi-phase: lab-faithful diagnostics and frozen-row coverage, then targeted fix | **Selected** |
| B. Renderer-field first: instrument the shared surface immediately, defer simulation | Good but incomplete; selected approach includes it as the first gate |
| C. Simulation-law first: add two-sided volume and curvature surface tension now | Rejected as the first step; the reproducer is not yet trustworthy |

## Selected design

### Step 0 — lab-faithful multi-phase diagnostic

Replace the current synthetic dam-break judge with a diagnostic that matches
production:

- `kBasinSubdivision=2` (0.5-cell pitch, volume 0.25), K5, six or eight
  substeps, at least 660 ticks.
- Terrain-walled basin from the Lighting Lab, not analytic shapes.
- Representative basins: water (liquid), sand (sand), clay (cohesive), snow or
  pumice (compacting), pebbles/gravel (granular sand).
- Frozen row snapshots at ticks 0, 60, 120, 180, 300, 480, 600, 660.
- Window metrics, not one tick.

Metrics:

- **Persistent detached**: particle at least 1.5 local-pitch cells above the
  local free surface, isolated from the bulk, for at least 30 consecutive ticks
  and not rejoined within 120 ticks. A transient ballistic droplet is allowed.
- **Corrected isolation**: nearest-neighbour distance relative to the actual
  rest pitch / local particle volume, or a neighbour count; never a fixed 1.0
  cell threshold.
- **Void topology**: 2D enclosed components, largest component area, total void
  area, and maximum vertical gap in cells. Probe radius must exceed the lattice
  covering radius.
- **Conservation**: mass and total volume, mean/max `J`, mean height, COM,
  kinetic energy, deterministic row hash.
- **Render-space crest ROI**: from the frozen rows, count texels/pixels with
  `D >= theta` that have no body coverage, and body coverage where `D < theta`.

Renderer instrumentation:

- Add a particle-field diagnostic view publishing `D`, `theta`, coverage source
  (body/marker/none), and `det F`. Make the two silent no-body paths observable.
- Add a CPU-mirror field test at lab spacing: `|D_gpu - D_cpu| <= epsilon`;
  assert `body coverage == 0` iff `D_cpu < theta`. Add a marginal synthetic
  lattice with a 1.5–2.5-cell gap to pin the closure limit.
- Keep the existing full-pool render test green.

### Measurement decisions

These are fixed now so the Step 1 verdict cannot drift with the measurement
setup:

- **Render scales.** Run the frozen-row coverage gate at two scales:
  (a) the existing deterministic 512×512 orthographic 12 m harness at
  approximately 14.2 px per native cell, and (b) the production-like
  1280×720/P1 crest ROI matching the reported Lighting Lab capture. Both must
  agree. If the verdict differs by scale, the finding is renderer
  under-coverage at the production scale, not a simulation void.
- **Baseline.** The ≤50% target is relative to the Step 0 lab-faithful
  diagnostic's own pre-fix window maximum. The old synthetic `18/216`,
  `void_cells=218`, `max_gap=5` figures are historical context only and are not
  the denominator. The live capture is a visual reproduction, not a metric
  baseline.
- **Rest.** The dynamic wave is judged over the full 660-tick window for
  detached/void/persistence. Rest-state gates use either the same run after an
  explicit settle criterion (kinetic energy and maximum displacement below
  threshold for 30 consecutive ticks) or a separate settled-pool scenario; the
  run is extended up to a bounded ceiling, and no damping is added merely to
  force rest. If the scenario never settles, the rest gate is recorded as
  unreached, not passed.
- **Mixed evidence.** If any family fails `D >= theta` with missing body
  coverage, fix renderer coverage first and re-run every family. Only remaining
  `D < theta` persistent voids enter the simulation step. The result may be
  two bounded changes — renderer, then simulation — each with its own council
  review; it is not forced into one change.

### Step 1 — decision gate

Render the frozen lab-spaced rows for every family.

- If `D >= theta` and the body coverage is missing, the defect is
  **renderer/field coverage**. Fix the field or its support first.
- If `D < theta` in the persistent void region, the defect is a **simulation
  particle void**. Proceed to Step 2.

No simulation-force commit is accepted before this gate.

### Step 2 — targeted simulation fix

Choose by the Step 1 evidence:

- **Global under-density / cavity**: add the missing compressive side of the
  existing volume response (set the grid volume target to contract when the
  sampled region is under-dense), bounded by a small `|J−1|` cap and gain. This
  is the smallest code path and reuses the existing 8×8 tile.
  **Recorded outcome (Task 4B): rejected.** The literal "compressive" direction
  (`J` up) contracts the edge material and *enlarges* an enclosed cavity; the
  void-closing direction (`J` down / expansion) closes the cavity but tears the
  free surface because scalar sampled volume cannot distinguish a void edge
  from a free surface. Seven bounded variants failed the joint gates; no change
  ships. The corrected premise is that the sign must follow the empirical
  void-closing direction and be gated by a directional (opposite-sector)
  surface classifier, which is a new mechanism, not this task. Recorded as a
  documented no-op.
- **Local detached sheet / pair separation**: use a frozen-sample pairwise
  attraction on the existing liquid list infrastructure, with a 1.5–2 pitch
  cutoff, free-surface gate, bounded per-substep shift, fixed-point
  determinism, no dense-cell exclusion, and wall-tangent projection. Port only
  the list/buffers/binds; do not port the branch's repulsion policy, tests, or
  unrelated commits.
- **Curvature surface tension (CSF)** is a follow-up only if the two bounded
  steps leave a persistent cavity. It is topology-aware but noisy at this
  field resolution and needs capillary-time-step validation.
- Renderer support scaling (`sqrt(det F)`, clamped) is a fallback only if the
  field coverage test proves under-coverage in legitimately dilated rows. It is
  not a hole fill.

### Solid audit

- Validate the current cohesive/compacting/granular mapping and activation for
  clay, snow, pumice, pebbles, and gravel.
- Correct the stale placeholder text in `assets/shaders/pbmpm/README.md`.
- Add solid families to the Step 0 diagnostic; do not add a new solid law until
  the law audit and field evidence identify a specific missing response.

## Per-step council review gate

Every implementation step in the plan is reviewed by an independent council
before the step is accepted or the next step starts. The council receives the
step's exact diff, test and metric evidence, the baseline it was compared
against, and the preceding gate decision. Author-only verification is not
sufficient.

The council keeps the three seats used for this design:

- PB-MPM/numerical physics: conservation, stability, sign/topology, wall and
  free-surface behavior, and whether the change addresses the root cause.
- Particle rendering: field coverage, closure limit, label/class handling, and
  whether visual evidence is honest.
- Engineering/YAGNI/reproducibility: scope, contract preservation, test quality,
  determinism, cost, and branch hygiene.

The council may not edit files. A step is accepted only when the council either
records a pass or records a bounded objection that the plan explicitly carries
forward with the user's approval. A failed step is reverted or revised before
the next step begins; a later step cannot be used to hide an earlier regression.
Each step handoff records the council verdict, unresolved objections, and the
evidence still missing.

## Acceptance criteria

- Persistent detached/isolated window-max is zero at rest, or at most 50% of
  the Step 0 lab-faithful pre-fix baseline during the transient.
- `max_gap` does not regress; total void area alone is not sufficient.
- Crest-ROI render-space interior holes are zero at both the deterministic
  512×512 harness scale and the 1280×720 harness scale, measured at footprint
  sample 0 through the blend-disabled layer-replace entry. The production P1
  four-sample entry, marker rescue, wall contact, and Windows/D3D12 are
  unmeasured and must not be recorded as passed.
- Existing full-pool no-hole test remains green.
- Mass and volume preserved; deterministic repeat hash identical.
- Rest state, when the explicit settle criterion is reached:
  `mean|J−1| < 0.01`, `max|J−1| < 0.03`; flat free surface within ±0.5 cell;
  maximum displacement below 0.01 cell/substep. An unreached rest state is
  reported as unreached, not passed.
- COM remains symmetric; kinetic energy does not increase.
- GPU cost and device bytes are recorded and within a stated budget.
- All families (water, sand, clay, snow, pebbles) pass their respective checks.

## Risks

- The density field is a 1–2-cell estimate; a void smaller than the closure
  limit cannot be removed by any renderer change.
- A two-sided volume response may mistake a free-surface support truncation for
  under-density and cause clumping; it must be capped and measured.
- CSF curvature from a coarse field is noisy and can impose a small timestep.
- A pairwise attraction can over-clump dense regions; it must be bounded and
  free-surface-gated.
- The lab seeding/schedule may differ from the diagnostic in ways that change
  the failure; Step 0 must close that gap before any fix.
- Windows/D3D12 remains unrun; Linux/Vulkan evidence does not establish it.

## Open items for the builder

- Exact synthetic vs actual lab region setup and the representative solid
  basins.
- Whether the first simulation fix is the volume-side term or pairwise
  attraction, based on Step 1.
- Numeric thresholds for the new void components and persistent-detached
  metrics.
- Cost budget and whether the diagnostic becomes a CI gate after it is stable.

## Council verdict recorded

- Rejecting the grid-gradient implementation is accepted.
- The rejection is not sufficient to reject the volume/cohesion family because
  the diagnostic is not production-faithful.
- The renderer holes are real particle voids at the closure limit, not a
  multi-layer/label-mask bug.
- The branch is not a base; port only the frozen neighbour infrastructure if
  needed.
- Solid-law work is deferred, and the placeholder documentation must be
  corrected.
