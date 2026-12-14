# MISSION — Material Maker technique KB → stylized PBR materials

Build a technique knowledge base from the Material Maker community library
(stylized tag), then use it to generate stylized PBR materials for PPR. Textures
are integrated through texture-forge, which packs/compresses the channels in the
format expected by the game.

## STOP

- Do not fix the Material Maker CLI exporter for community `.ptex` files. They
  crash it, and they do not need to be rendered. A `.ptex` is JSON: read it.
- Do not automate the Material Maker GUI, Xvfb, Wayland portals or file dialogs.
- Do not “migrate” or export the community library to PNG maps.
- Rendering/export is only for graphs we compose. If one of our own graphs
  crashes the exporter, bisect it node by node and log the cause in
  `kb/problems.md`.

## SOURCE

`https://www.materialmaker.org/materials?type=material&count=10&license_mask=0&tag=256`
(tag 256 = Stylized). Each material has `/material?id=<id>` and a preview at
`/data/materials/material_<id>.webp`. Download links are on the page; do not
guess URLs. `kb/credits.md` lists id, title, author and license for every
material that informed a card.

## TARGET

Channels: albedo, normal, roughness, metallic, transmission, emissive (height
and AO as intermediates). Stylized look. Engine conventions (normal orientation,
channel packing, colour space, resolution, tiling, formats) come from the game
and texture-forge. Unstated assumptions go in `kb/conventions.md` and are
flagged.

## WORKING RULES

- Batches of at most 10 materials; save after each; keep `kb/progress.md` current.
- Never invent node names/parameters. Verify against Material Maker definitions
  or the node catalog. Mark anything unverified `UNVERIFIED`.
- Prefer deterministic scripts over reading raw JSON in context.
- Cards are abstract (technique, structure, parameter ranges); no whole graphs or
  embedded shader code.
- Ask only when truly blocked; otherwise pick a default, write it down, continue.
  Max 3 attempts on a blocker, then log it in `kb/problems.md` and move on.
- Do not modify engine core code without asking. Use the game’s existing
  texture/material loading path.

## PHASES

0. **Orient.** Find the material list/loading path/formats/naming; write
   `kb/needs.md` and `kb/conventions.md`.
1. **Harvest.** Download `.ptex` + previews into `kb/raw/`; write
   `kb/manifest.json`.
2. **Format.** Open 5 diverse `.ptex`; write `kb/ptex-format.md`.
3. **Structural extraction.** Write `kb/tools/analyze_ptex.py`; emit
   `kb/parsed/<id>.json` and `kb/stats.md`.
4. **Vocabulary and cards.** Write `kb/nodes.md` and 25–40 cards in
   `kb/cards/`.
5. **Executable cards.** Build a minimal subgraph per card, validate against the
   catalog, render, and set `validated`.
6. **Generation skill and gates.** Write `kb/index.md`, `skill/SKILL.md`, and
   `skill/gates/`.
7. **Placeholder set.** Generate every item in `kb/needs.md`; export under the
   swap contract; save graph + contact sheet next to maps.
8. **Integrate and verify.** Load through the game path; confirm real
   meshes/tiles, normal orientation, tiling, colour space; report weak materials.

## CHECKPOINT REPORT

At the end of every phase: what was done, files written, counts, problems and
decisions, next step. Do not start the next phase before writing it.

## DONE

- Needs/conventions documented; 25+ cards, most validated, with provenance.
- Generation skill and working gates.
- A placeholder for every needs item, exported under the swap contract and
  displayed in the game.
- Honest report of weak materials and why.
