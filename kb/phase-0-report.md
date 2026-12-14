# Phase 0 checkpoint — orient

## What was done

- Inspected the installed worldgen pack: **91 material descriptors**, 61 terrain
  surfaces with `arh_`/`mat_` bindings, 30 particle or fixture records.
- Read the material/texture descriptor contract in
  `tools/texture-forge/docs/ADDING-A-MATERIAL.md`.
- Read the runtime path in `game/colony/Content.Descriptors.cpp`,
  `Content.cpp`, and `assets/shaders/grid_tiles.slang`.
- Read the Forge pack/cook/encode implementation:
  `forge/cook/arh.py`, `forge/cook/material.py`, `forge/cook/encode.py`,
  `encode/TextureForgeMips.cpp`, `encode/TextureForgeCodec.cpp`.
- Read the art constraints in `docs/game-design-constraints.md`,
  `docs/PPR.png`, and the Astra guidance under
  `tools/texture-forge/output/astra-review/` and `astra-quality-review/`.

## Files written

- `kb/needs.md` — 25 launch materials with one-line stylistic briefs, channel
  needs, selection rationale, and the deferred 66-material catalog.
- `kb/conventions.md` — tile/extent/period, role and channel packing, colour
  space, normal conversion, tint rule, Material Maker → Forge map mapping, swap
  contract, and explicit UNVERIFIED assumptions.
- `kb/progress.md` — done / in progress / next / decisions / blockers.
- `kb/phase-0-report.md` — this report.

## Counts

- Registered materials: **91**.
- Terrain materials with ARH: **61**.
- Particle/fixture records: **30**.
- Launch set: **25** (5 sediment, 6 igneous/metamorphic, 6 ore/metal,
  3 crystal/translucent, 3 organic/fluid, 2 built, plus water/magma).

## Problems and decisions

- The pack is far larger than the mission's 15–25 suggestion. A 25-item launch
  set is the default; the remaining 66 reuse the same cards later. Changing the
  roster does not change the swap contract.
- PPR’s normal role is BC5 **octahedral**, but Forge’s encoder takes ordinary RGB
  tangent normals and converts them. The KB will keep Material Maker RGB normals
  and let Forge do the conversion.
- The runtime multiplies albedo by `color_rgba`. Placeholder descriptors will use
  white tint so Material Maker colour is not double-tinted.
- Normal green orientation and MAT defaults are not yet visually verified; both
  are recorded as UNVERIFIED in `kb/conventions.md`.

## Next step

Phase 1: harvest the stylized-tag library (`.ptex` + preview `.webp`), record
id/title/author/license, and write `kb/manifest.json`.
