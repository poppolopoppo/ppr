# Worldgen Scale and Variety Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Qualify the imported worldgen rules for interesting, traversable worlds at the intended physical scale, and retune rules that demonstrably miss that goal.

**Architecture:** Compare the pre-retune, current, and candidate packs through the same production worldgen entry point. Use per-rule and spatial evidence to choose authored changes; keep the art and fixed Lighting Lab constant until the final combined check.

**Tech stack:** PPR's C++ worldgen, TOML descriptors, existing worldgen diagnostics and Vulkan captures, existing sim/game test harness.

**Spec:** This plan's scale, variety, and release gates; paired with the [Material Maker migration plan](2026-12-09-material-maker-texture-migration.md).

## What needs scrutiny

The seed-42 generation and replay evidence under `out/taau-pre-merge-review/material-backport/seeded-worldgen.787IUY/` established successful, deterministic outputs. It did not establish variety, playability beyond the start checks, or sound density across sizes.

| Profile | Sites at 1024 / 2048 / 4096 | Placed features excluding start | Omissions | Magma vault fills |
|---|---:|---:|---:|---:|
| Frontier | 120 / 480 / 1920 | 43 / 140 / 547 | 3 / 2 / 21 | 1 / 6 / 18 |
| Hollows | 125 / 500 / 2000 | 41 / 129 / 520 | 5 / 13 / 48 | 0 / 0 / 0 |

- **Landmarks:** The magma vault paints a 100-cell-wide outer shell (33⅓ m), while its two rules use 16 m and 18 m spacing. Layout sites are authored at 18 m and 20 m. These are different constraints, and the reservation prevents overlaps; the numbers warn that a large footprint may have few feasible placements in a small biome patch. Measure occupied footprints versus usable biome widths and rejection causes. Hollows' absence of magma in three sizes at one seed is a specific question about Ember coverage and eligibility, not proof it must have a magma vault on every seed.
- **Density and readability:** Both layout site totals hit their configured maxima in these runs, and the 1024 maps have more placed features per square kilometre than the 4096 maps (Frontier about 369 vs. 293; Hollows about 352 vs. 279). That may be desirable near the player or too busy; inspect local clustering, repetition, and open space before changing the caps. Aggregate segment count alone measures neither passage length nor traversability.
- **Scaling:** `Sim.WorldGen.Definition.cpp` keeps spacing and geometry dimensions physical. It rounds scaled counts, ceilings nonzero worm/deposit/connection populations, floors nonzero feature maxima at one on smaller maps, and scales the vertical reference with edge length. With the common authored landmark counts `min=1, max=24`, the 1024 recipe has `min=0, max=2`: a plausible placement target, not a landmark guarantee. Review each floor and rounding rule against the purpose of that family. Preserve the three-cells-per-metre contract rather than shrinking rooms and actors to squeeze in counts.
- **Variety and initial matter:** Both profiles currently have 25 equivalent placement rule families and the same authored maximum proposal sum (1,163,264 for those rules alone), with mostly close spacing and common count templates. Measure whether different biomes and layout produce genuinely different exploration. The 40 retired gas fills can make caves more legible or remove useful variation; verify the latter with evidence rather than reinstating the entire retired cohort.
- **Pressure fixtures:** Both Frontier seed-42 GPU pressure tests stopped at the old `13044` starting-particle assertion. The new pack changes the starting matter population; startup success or a changed assertion does not demonstrate stability. Preserve the old reproduction separately if its geometry is no longer represented, and qualify the new real cohort.

## Global constraints

- 1024 is the playable target. 2048 and 4096 are authoring/preview sizes; check successful generation and meaningful density there without redesigning 1024 around them.
- Preserve fixed Lighting Lab, material IDs, actor dimensions, footprint clearance, guaranteed resources, closed matter fills, checkpoint identity, and existing generation work limits. Preserve cancellation and hard-limit errors. Optional omissions must be observable and explained by eligibility or placement, not silently counted as success for required content.
- Compare like with like: same generator where compatible, seed, map extent, texture set, render settings, and cameras. Record intentionally incompatible historical fixtures; do not corrupt the comparison by regenerating an alleged baseline with candidate rules.

## Review focus

- A rule survives TOML validation but is absent on most playable worlds.
- An attractive large landmark fits the map but spans incompatible biome cells or crowds another formation.
- A healthy corridor count hides impassable bottlenecks, disconnected basins, or collapsed optional links.
- Smaller maps get overly repetitive because of count floors; larger maps lose visual density or exceed work limits.
- A fill registers successfully but leaks, is visually hidden, or seeds an unstable particle workload.

## Task 1 — Baseline and measure actual generated worlds

**Files:** `assets/worldgen/default/{worlds,biomes,fields,features,rules}/`; `lib/engine/sim/worldgen/Sim.WorldGen.{Definition,Layout,Geometry,Start,Matter}.cpp`; `game/colony/WorldGen.Export.cpp`; evidence under `out/worldgen-scale/`. Review the `fa45314d` authored diff, the approved vault variant, and the adapted optional-biome/routing changes separately.

- [ ] Pin the pre-retune and present packs and record their hashes and generator build. Use `out/build/clang-rel/game/app.game --worldgen-preview --worldgen-root=<pack> --worldgen-profile=<profile> --worldgen-seed=<seed> --map-size=<edge> --worldgen-output=<dir>` to generate real terrain and initial matter. Start with Frontier, Hollows, and procedural Lighting Showcase at 1024 for seeds `0..15` plus `42`; run `0, 1, 7, 15, 42` at 2048/4096. Reuse matching seed-42 evidence and reserve `100..107` at 1024 as a holdout. Archive commands, identities, durations, outputs, and failures. Fixed Lighting Lab is a control, never a proxy for generated worlds.
- [ ] Build a compact per-seed review from the compiled plan, generated geometry, and raster results. Reuse the production preview diagnostics, and add narrowly scoped export fields only where needed: planned and placed instances per rule; physical bounds and spacing; optional biome/site absence and placement rejection causes; distributions of biome-area and boundary widths; carve fraction, corridor length, largest connected accessible area, and start-to-landmark routes. Distinguish actor-traversable space from a visual pocket, and evaluate sealed landmark accessibility from outside the seal rather than requiring it to be connected. Report values in metres, actor widths and area-normalized counts, plus generation attempts and known scratch. Confirm the diagnostics detect a missing required site, an omitted optional landmark, and a disconnected or too-narrow passage rather than treating them as zero-length successes.
- [ ] Review matched full maps, start views, and same-metre terrain crops with a ruler, actor silhouette and landmark labels. Inspect play at 1024: opening route and resources, a loop and its alternate route, distinct silhouettes and landmarks, ore and pocket sizes, and the mix of quiet space and discoveries. Compare Frontier's and Hollows' actual play patterns and record what the artist/player should be able to recognize. Turn the measured baseline and existing gameplay dimensions into per-profile targets for discovery, rarity, density, and clearance before tuning; do not invent engine-wide thresholds or tune on the holdout.

## Task 2 — Retune authored rules where evidence warrants it

**Files:** Only the implicated Default TOMLs; `docs/worldgen-content.md` if an authored scaling contract changes; `game/colony/WorldGen.Preview.Tests.cpp` and `lib/engine/tests/sim/Sim.WorldGen.Tests.cpp` for the exposed contract. Avoid generator changes unless the rule data cannot express the accepted design.

- [ ] Split the findings by scale, distribution, traversability, and fill. Distinguish guaranteed opening landmarks, biome signatures, and rare optional sites. Tune counts, depth bands, footprint/reservation, and spacing by role instead of using one count for every feature. For Ember/magma, decide from the matrix whether Hollows should be quieter, offer an uncommon deep landmark, or guarantee access to Ember; do not force a vault into every map or compensate blindly with more proposals.
- [ ] Retune the smallest coherent sets in scratch and compare per-seed distributions and matched in-game crops to the baseline. Verify crawl spaces, entrances, pockets and galleries against actor/dig/place mechanics, not the screenshot zoom. Check intentional differences between the three profiles, the world-space size of large features at every edge, and repeat frequency at 1024. If testing returning gas or another omitted feature family, evaluate a small profile-specific sample and measure encounter value, solver load and visibility before expanding it.
- [ ] Add targeted regression assertions for any changed guarantee or scaling behavior. Preserve established forecast caps and distinguish optional skips from hard failures. Verify required exposed resources, support and clearance, sealed fills, absence of illegal overlaps, route widths, bounded work, and deterministic replay. Run the existing layout/preview/sim tests, all affected definition validators, and the held-out 1024 generation matrix. Recheck the larger sizes for the original failure cases and per-area drift.

## Task 3 — Qualify the combined release

- [ ] Verify actual initial liquid particles and fills in the new worlds. Replay the seed-42 onset and late-dig stability cases with a measured valid workload. Keep the prior failure scenario as its own regression where feasible; reject changing `13044` solely to bypass initialization. Preserve the solver assertions and verify the dig has the intended size, interaction and timing.
- [ ] Rerun checkpoint/find-by-ID, native Vulkan coverage and fixed-camera checks after integrating the Material Maker packs. Repeat selected playable seeds with final art so landmark silhouettes, material readability, light sources, and travel routes are judged together. Archive failing seeds and accepted exceptions. Any existing Windows/D3D12 runtime gap remains explicit.

**Exit:** Each profile meets the reviewed discovery, rarity and clearance targets on the measured and held-out seeds. Generated features read at a consistent physical scale, optional absences are intentional, traversal and fills behave in play, work stays bounded, and deterministic replay and targeted tests pass. Neither a compile-only profile validator nor a montage of hand-picked successful seeds is a substitute for this gate.
