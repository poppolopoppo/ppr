# HRC implementation checklist

Status at 2026-11-24. Source: `docs/superpowers/plans/2026-11-24-explicit-terrain-transport.md`.

## Baseline and merge gates

- [x] Archive the dirty tree and untracked files before P0a
- [x] Commit assets and textures (`cdbef570`, `81a4d7f6`)
- [ ] Independent code review of the particle/lab changes
- [ ] Interactive visual acceptance of the redesigned Lighting Lab
- [ ] Windows/D3D12 early smoke after the guard removal
- [ ] Full Windows/D3D12 merge gate (routine + GPU + app launch + timestamps)
- [ ] Commit the validated code/lab changes (currently uncommitted)

## Particle migration and unification (pre-plan work)

- [x] Copy stylized textures into the default pack
- [x] Migrate particle optics and diggable-terrain particle forms
- [x] Palette particle form and HRC particle-owned occupancy
- [x] Unified solid/liquid surface field (no direct solid path)
- [x] Particle-hole fix (total density seam fill; reproduction zero)
- [x] Solid-size calibration to the shared surface radius
- [x] Focused particle/hole/GPU gates and the frozen capture

## HRC Lighting Lab preamble

- [x] Dedicated opaque `lab_seal`; dig coupon keeps `lab_wall`
- [x] Compacted rooms and preserved spawn/floor/camera/seed
- [x] Full-width ceiling lamp over free-standing colored panes
- [x] Three colored lamps and two concentric pillar rings
- [x] Transparent inner pillar ring is colored
- [x] White-lamp pile room with open space beneath the tiers
- [x] Cohesive-clay/compacting-snow basins and gas chambers
- [x] Nine focused Lighting Lab tests

## P0a — settings and inspection migration

- [x] Remove `m_cascade`/`m_transport` from display settings and all aggregates
- [x] Persisted overlay normalization and old-overlay load/save/reload test
- [x] De-cascade inspection; remove `jump`/`cascade` modes
- [x] Move material-inspection and settlement fixtures into P0a
- [x] Update config/UI/display-exercise/ColonyPanel call sites and tests
- [x] Focused config/display/UI/inspection/settlement/lab gates

## P0b — remove RC transport

- [x] Delete the Vulkan-only `preflightScalarPilot_` guard
- [x] Make HRC the only runtime transport; remove the transport enum/fields
- [x] Stop creating/encoding RC visibility, jump, cascade and fine resources
- [x] Delete RC shader modules and test probes
- [x] Delete RC trace/fine test files and entries; replace cascade with scalar
- [x] Extend codec entry with the tagged production gate
- [x] Add `WILL_FAIL` negative-control entry for rejected codec gates
- [ ] Delete dead RC host/codec declarations and resource fields
- [x] Adapt the settlement held-publication assertion to HRC (source/CH, no cascade store)
- [ ] Delete unregistered RC test definitions/helpers from the scalar test file
- [ ] Migrate the `receiveOnlyCell` Lighting Lab consumer
- [ ] Update the memory-ledger accounting test
- [ ] Update shader/app/renderer/root codemaps and profiling markers
- [ ] Run the complete P0b leaf manifest and no-reference audit

## P1 — CH sampling and halo regression

- [x] Restore `weight_sum` normalization with the no-rejection bypass
- [x] Use the containing probe for all-rejected taps
- [x] Component-wise sink rule; reject only across opaque cells
- [x] Keep the particle composite unmasked and explicit
- [ ] Fix filter kernel/border semantics and validate unfiltered octants
- [ ] Add dedicated CH-boundary/halo probes (normalization, 1-cell strip, sink wall vs particle)
- [ ] Test the alternating-sector `sin4` low-pass and DC conservation

## P2 — explicit medium, stop and scatter

- [x] Add the per-cell role publication (role buffer + resolve write)
- [x] Add the ordered medium truth table
- [x] Migrate presentation readers to the role grid (terrain exclusion, base retirement, background coverage)
- [x] Add the per-cell `HrcMediumRecord` (sigma/source/scatter/flags)
- [x] Implement the medium publication from immutable inputs
- [x] Add exact-zero termination and the optical-depth clamp
- [x] Restore per-hit gather for opaque-equivalent cells and keep the precomputed
  order only for transmissive media. Drop `hrcOpenFraction` and the binary
  open-neighbour set that caused the blocky artifact. The open-room strength
  gate is ≥2.0×; the sealed baffle measures leakage instead (≤2%).
- [ ] Add per-entry binding manifests and RW/SRV split
- [ ] Migrate all ownership readers and availability gates
- [ ] Add the medium/scatter/stop/lifecycle probes and frozen A/B

## P3 — density retune

- [x] Define cohorts, relative uplift and document the delivered bands
- [x] Extend the migration script with tiers and idempotent retune mode
- [x] Retune all eligible materials; exclude sinks/liquids/gases/glass
- [x] Assert the delivered opacity bands, population spread and achromatic σ; test retune scope and idempotence

## P4 — terrain shading rewrite

See the [accepted P4 replacement plan](2026-11-25-p4-shading-rewrite.md).
Measured and open gates are listed in the [Vulkan qualification record](2026-11-25-p4-vulkan-qualification.md).

- [x] Bake and register ARH maps: 48 per pack, 50/49 material references, 4,828,479 packed PNG bytes per pack
- [x] Admit and publish the terrain data map with one 128-byte palette ABI; Vulkan round-tripped the second row in all three mirrors
- [x] Correct terrain texture gradients to the reconstructed content lattice (native/1× unity; Hable 0.5 per axis). Vulkan fragment probe: native mip 3, Hable footprint mip 2, native/default unity readback identical
- [x] Apply diffuse-only AO, normalized roughness and bounded, virtual-eye height lookup to resolved terrain. FP32 oracle: 24 relief/roughness cases, max error `1.87e-9`; head-on shifts `±0.0025` UV
- [x] Bound terrain-only diffuse CH anisotropy. Vulkan: 21 DC channel comparisons matched the same-backend legacy bits exactly; the separate `π × mean` reference differed by at most one ULP due to evaluation order. Specular and its inputs matched in all 20 cases; peak `E / DC` was `3.0`.
- [x] Run Linux/Vulkan phase-end gates: routine 58/58 (core passed on the matrix run), GPU validation 15/15 including codec and scalar model
- [x] Measure Frontier steady and replacement cache/descriptor counts; physical GPU bytes remain unmeasured
- [x] Qualify fixed-tilt P=1 relief visibility and analytic lookup: centre 2.41 px, off-axis 4.33 px; analytic signed lookup max error 0.06063 px
- [ ] Verify frozen linear controls, native-R pan/stop and four-phase static stability

## Deferred decisions

- [ ] **Opaque-pillar quads — deferred by the user after the 2026-11-26 trial.** The per-sector draw filter (`638b691a`) and the background cubic (`24b90132`) are retained. The 12-sweep native fill was rejected (7/8 pillars below the 82% contrast floor); 624 one-sided continuation variants passed at most the former-switch median, never the same-side ceiling. A display-only front-face light model (room light on the camera-facing side) is the remaining option and needs the four-sided directional measurement; not started.
- [x] Meet the front-on terrain GPU gate: single unshifted ARH fetch improved +11.54% to +8.72% against pre-P4
- [ ] Resolve the +2% frame GPU gate and establish the Lab timing control
- [ ] Run the Windows DXIL/D3D12 gates

## P5 — full HRC overlays

- [x] Add transport, sigma, ownership, occupancy, source, scatter and CH AC modes
- [x] Read the published HRC medium, cell role and CH; no alternate transport path
- [x] Bind the enum values together with the shader/UI branches
- [x] Smoke every mode for non-blank, mode-distinct output; see the [CLI captures and difference matrix](2026-11-25-p5-vulkan-qualification.md)

## P6 — per-probe RGB radiance circles

- [x] Evaluate accepted CH along the probe-to-pixel direction; retain `x/(1+x)`
- [x] Draw three directional rings per probe with radius/zero-channel/tie rules
- [x] Add the 2x2 probe mapping, 3x3 neighborhood, sink muting, bounds and fades
- [x] Validate opposite-direction and uniform radii, the analytic bridge AC
  fit, unequal/equal/zero channels and two zoom levels; see
  [P6 Vulkan qualification](2026-11-25-p6-vulkan-qualification.md)

## Test infrastructure

- [x] Fix the RawChannel full-ring producer/consumer deadlock (Sol, GDB-verified; 5,000 MPSC iterations)
- [ ] Apply the oracle test-cost cleanup plan and split `gpu_device` from `gpu_validation`
- [ ] Make the long-test watchdog fail fast on repeated stalls without completion
- [ ] Re-run the full regular/GPU matrices after the test scheduling changes

## CH display ABI and background reader trial

See [Format C implementation trial](2026-11-26-ch-temporal-model-evaluation.md#format-c-implementation-trial-bilinear-retained).

- [x] Implement the RGBA16F DC / 20-byte AC display pair and independent device-allocation ledger; keep the 32-byte feedback ABI and the four masked terrain taps.
- [x] Accept Stage 1 on the matched SDR noise controls and paired GPU evidence. Linear RGB9E5-step equality and whole-frame no-growth remain unverified.
- [x] Trial the prescribed background-only cubic. Matched coarse-knot p95 fell 62.88%; static fixture RMS was zero.
- [x] Accept Stage 2 within the selected reader's predicted smooth p95 (.00193533 Y measured vs .001993 Y predicted). The former .0015 Y ceiling was inconsistent with that model. Whole-frame no-growth remains inconclusive.
- [ ] Verify linear RGB9E5-step image equality, native incident-light attribution, live four-attempt warm toggle, feedback-byte equivalence and DXIL/D3D12.
- [x] Skip Stage 3: the background reader reduced the coarse knees by 63%; there is no terrain attribution. Keep the four masked terrain taps.

## Verification and handoff

- [ ] Full routine matrix on the final tree
- [ ] Full GPU-validation matrix on the final tree
- [ ] Format/check/semantic-style and Slang/SPIR-V batch
- [ ] Post-P2 frozen capture and particle-field timing comparison
- [ ] Windows/D3D12 validation recorded as passed or explicitly unrun
