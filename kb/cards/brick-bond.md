# brick-bond

- **effect:** Readable brick/block bond with mortar, bevel and chipped arrises.
- **when_to_use:** Masonry, brick walls, floor tiles, pavers, and manufactured block surfaces.
- **inputs:** Brick pattern; mortar mask; grain.
- **recipe:** `bricks3` (pattern 0-2, rows 8-16, columns 2-4, row_offset 0.5-0.7, mortar 0.02-0.08, bevel 0.02-0.06) -> height; outputs -> `colorize`, `normal_map2`, `occlusion2`.
- **params:** brick rows 8-16, columns 2-4; mortar 0.02-0.08; bevel 0.02-0.06; corner 0.05-0.2.
- **drives:** height, normal, AO, albedo, roughness
- **stylization_notes:** Vary brick colour/value per cell and chip a few corners. The bond must remain readable at 32 px; mortar is a value break, not a black line.
- **failure_modes:** Perfect grid; mortar too wide; no chipped corners; every brick identical.
- **seen_in:** [129, 950, 629, 651]
- **validation:** fallback renderer; passed gates in masonry
- **validated:** true
