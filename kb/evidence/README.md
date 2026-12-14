# Evidence — full community port

- `qa-preview.html` — interactive DDS-decoded QA preview of the 67 materials.
- `qa-preview.png` — 67-card overview grid.
- `qa-preview-channels.png` — 67×8 channel matrix decoded from installed DDS.
- `qa-preview.md` — legend and result summary.
- `mm-port-contact.png` — final 67-set lit contact sheet.
- `mm-retake5-contact.png` — round-2 sheet: five retakes, redder ruby, magma_rock, salt control.
- `mm-retake-contact.png` — the first 20-material retake sheet.
- `mm-retake8-contact.png` — the second 8-material retake (autunite, crystal, diamond, emerald, pebbles, magma, laterite, gneiss).
- `mm-retake3-contact.png` — round-3 sheet: re-sourced crystal, emerald and pebbles.
- `mm-replace4-contact.png` — round-4 sheet: crystal, sand, anhydrite, regolith, chalk, dolomite, conglomerate.
- `mm-rework-contact.png` — close-up of the reworked chalk, slime, salt, ice,
  pumice, obsidian, rust and water sets.
- `mm-port-credits.md` — PPR id → CC0 source id/title/author/license.
- `game-frontier-start.png` — real GPU preview of the terrain with the installed
  community textures.
- `game-frontier-surface.png` — surface-level view showing brick faces, mortar
  and bevels.
- `game-frontier-texture.png` — 2 m texture close-up of the installed masonry.
- `game-showcase-start.png`, `game-showcase-surface.png`,
  `game-showcase-texture.png` — second GPU preview capture set.
- `pack-verification.json` — installed DDS vs current source maps (67/67).
- `pipeline-evidence.md` — evidence list for the Material Maker pipeline:
  community sources, no PPR synthesis, DDS compression and verification.
- `pipeline-provenance.txt` — output of `kb/tools/verify_provenance.py`.
- `channel-coherence.json`, `channel-coherence.md` — cross-channel audit of 21 materials.
- `game-acceptance.txt` — final validation and acceptance log excerpts.
- The `game-*.png` captures are current for the round-4 installed pack.
- `measure_albedo.json`, `measure_normal.json`, `measure_arh.json` — Forge DDS
  measurements for the community sandstone at 256² and the full mip chain.

The pipeline audit is in `kb/retake-pipeline-audit.md`; cross-channel
coherence is checked by `skill/gates/check_coherence.py`. The interactive
preview samples the height channel once for a UV bump offset, and loads ARH/MAT
height for particle materials that have no surface binding. The GPU preview
process aborts at shutdown after writing these captures; see
`kb/problems.md`. The captures themselves are complete. `--worldgen-acceptance`
passes with 376 texture entries; see `game-acceptance.txt`.
