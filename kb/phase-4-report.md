# Phase 4 checkpoint — vocabulary and cards

## What was done

- Reviewed `kb/nodes.md` (251 observed node types) and `kb/stats.md`.
- Wrote **34 reusable technique cards** in `kb/cards/`, each with effect,
  when-to-use, inputs, canonical node recipe, parameter ranges, channel targets,
  stylization notes, failure modes, `seen_in`, and validation state.
- Coverage includes height-first workflows, gradient-map colouring, beds,
  laminae, fissile plates, joints, conchoidal scars, vesicles, granite, gneiss,
  bricks, planks, atlas/scatter, tiling-safe warp, multi-scale FBM, domain warp,
  directional streaks, Kuwahara, posterize, cavity AO, edge wear, curvature,
  roughness masks, metal masks, emissive masks, translucent fake, crystal
  pockets, bark, sand, planar breaks, dirt, water, and emissive fissures.

## Files written

- `kb/cards/*.md` — 34 cards.
- `kb/tools/build_cards.py` — reproducible card source.
- `kb/index.md` — one-line index of all cards.
- `kb/progress.md` updated.

## Counts

- Cards: **34**.
- Cards with a corpus `seen_in`: **34**.
- Cards validated after Phase 5: **25** (`validated: true`).
- Cards still false: 9 — `plank-grain`, `tile-atlas-scatter`,
  `directional-streaks`, `painterly-kuwahara`, `edge-wear`, `curvature-mask`,
  `scatter-pebbles`, `bark-directional`, `sand-ripples`.

## Problems and decisions

- The 25 validated cards are exercised by the 25 generated materials. The nine
  false cards are not represented in the launch roster; they remain candidates
  for later materials (wood, bark, sand, pebbles, wear-focused props).
- Cards use only verified node types from `kb/raw/node_defs/`.

## Next step

Phase 5: build a minimal graph per card, validate every node against the
catalog, and render.
