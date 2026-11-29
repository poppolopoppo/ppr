# HRC Lighting Lab Implementation Plan

> **For agentic workers:** use `executing-plans` inline and retain the test
> evidence. Leave all edits uncommitted.

**Goal:** turn the existing fixed lab recipe into an HRC showcase and a
deterministic comparison of the shipped matter laws.

**Architecture:** retain the ordinary world, material, solver and presentation
paths. Use authored optics plus the existing fixed cell recipe; no renderer
recognizes the lab.

**Spec:** the user's approved lab redesign and zero-RGB pane clarification.

## Constraints

- Keep the 1024 edge, `productionRoot()`, spawn `(744.5, 16.5)`, two-cell
  floor and overview camera unchanged.
- Keep hole-fix and rounded-square calibration edits. No RC feature, shader
  change, explicit-medium change, staging or commit.
- Allow source/test preparation alongside the hole-fix matrix; do not rebuild
  or change staged content until that matrix and its one capture finish.

## 1. Pin the recipe and content contracts

- [x] Extend `game/colony/WorldGen.LightingLab.Tests.cpp` with independent exact
  corners/interiors for all moved stations. Check dedicated opaque, non-diggable
  `lab_seal` with a solid element, no particle form, and retain the old
  `lab_wall` authoring assertions at a dedicated dig coupon at `(724,40)` (2×16).
- [x] Assert pane footprint, vacuum controls, zero RGB/strength 1
  participation, explicit absorbing sigmas and their per-channel transmission
  ordering. Assert the lamp and all cells of the eight 9×9 pillars, with vacuum
  gaps. Assert seeds, temperatures, volumes, IDs, all phases and the resolved
  sand/cohesive/compacting/liquid laws.
- [x] After the matrix and the original capture queues stop, build `game.tests`
  with these test changes only. The new recipe expectations failed on the
  old lab (`red-ctest.log`). The original capture never launched.

## 2. Install the recipe and verify

`game/colony/WorldGen.LightingLab.cpp` owns the cell placement and initial spans.
Use the existing profile/palette and matter table interfaces. Size/position:

| Area | Fine-cell placement |
|---|---|
| Upper dark, aperture, emitter, colored L, transmission | x=32/232/432/632/832, y=768, 144×112; one 16-cell exterior aperture |
| Matched open/sealed/glass doors and one-cell control | x=32/232/432/632, y=512, 144×112; same 24-cell inner doorway |
| Pillar room | `(832,512)`, 144×112; lamp `(904,568)`, pillar offsets axis ±28, diagonal ±20 on both axes |
| Seam / swatches / Cornell | seam retains crossed native x=127/128 and y=383/384; compact swatches above `(432,256)` slab; Cornell at `(800,256)`, 48×48 with a continuous neutral outer seal |
| Bottom basins | x=32/152/272/392/512, y=32, 96×80; original sand/water/magma 48×16 and new clay/snow 24×16; start at y=34 |
| Gas chambers | x=752/872, y=32, 96×80; oxygen and steam each have 8×8 separated seeds |

- [x] Add the authored `lab_seal` and element, `lab_spectrum_lamp`, `lab_pane_warm`,
  `lab_pane_cool`, and `lab_clay` particle material to the pack and lab palette.
  Pane sigmas are `(0.02,0.32,0.70)` and `(0.56,0.12,0.025)` per metre; document
  the temporary strength-one, zero-RGB participation encoding. Keep old clear
  door glass receive-only. In `MatterRuntime.cpp` share the existing `clay`
  family and calibration with `lab_clay` (same seam as `lab_magma`).
- [x] Use the permanent seal for boundaries, the floor, dividers and pillars;
  retain lab wall only for the dig coupon. Preserve the old color/emitter
  materials as interior details, not as a shell's only barrier.
- [x] Run the format Fix/Check/Semantic batch, validate content references, then
  rebuild `game.tests` and `app.game`; run `game.tests.lighting_lab` and affected
  game/content profile gates. Rerun `services_window` with the project
  suppression and preserve any remaining environmental leak report. No modified
  Slang entries; reuse the hole-fix shader evidence.
- [x] Capture the redesigned lab once and distinguish the measurements from
  unverified results. The GPU timings do not establish a game-scale
  before/after delta or replace interactive visual inspection.

Prioritize regressions in full shell opacity, intentional aperture shapes,
partitioned colored transmission, stable spawn/overview, and matter-law/table
identity when reviewing.
