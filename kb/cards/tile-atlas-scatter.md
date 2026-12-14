# tile-atlas-scatter

- **effect:** Reuse a small set of variants through an atlas and scatter them without visible repetition.
- **when_to_use:** Pebbles, debris, tiles, leaves, patches, and any material needing local variation.
- **inputs:** 2×2 or larger atlas; placement mask.
- **recipe:** `tile2x2` (repeat to build 4/8/16 variants) -> `tiler` (Tile X/Y 2-8, Overlap 2-4, Scale X/Y 0.1-0.5) or `splatter` (Count 10-60, Rnd Scale 0.2-0.5).
- **params:** atlas 2×2 to 4×4; tiler overlap 2-4; splatter count 10-60; scale variation 0.2-0.5; rotation 0-180.
- **drives:** albedo, height, normal, AO, roughness
- **stylization_notes:** The atlas is a memory/quality trade: variants must differ enough that the eye cannot lock onto one. Offset placement by a low-frequency mask.
- **failure_modes:** Visible atlas seams; identical instances; uniform scale; no contact shadow.
- **seen_in:** [111, 950, 2014]
- **validated:** false
