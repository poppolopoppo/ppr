# jointed-columnar-rock

- **effect:** Blocky jointed rock with columns, cross-joints and beveled edges.
- **when_to_use:** Basalt, bedrock, columnar joints, cracked concrete, and chunky masonry-like rock.
- **inputs:** Voronoi/cellular mask; edge detector; fbm grain.
- **recipe:** `voronoi2` (scale_x 4-12, scale_y 8-20, stretch_y 2-4) -> `edge_detect` (Size 9-15, Width 1-3) -> `bevel` (size 1-4, distance 0.03-0.12) -> `blend2` with fbm2 grain.
- **params:** column width 18-44 px at 256; cross-joint spacing 45-110 px; bevel 1-3 px; edge threshold 0.3-0.7.
- **drives:** height, normal, AO, albedo, roughness
- **stylization_notes:** Break the grid: offset columns, terminate some joints, and vary column width. A complete honeycomb reads as a diagram.
- **failure_modes:** Uniform cells; complete grid; no cross-joints; joints wider than the column.
- **seen_in:** [1215, 497, 498]
- **validation:** fallback renderer; passed gates in basalt, bedrock
- **validated:** true
