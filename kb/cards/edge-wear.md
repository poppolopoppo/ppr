# edge-wear

- **effect:** Mask exposed edges and arrises for wear, chipping or dust.
- **when_to_use:** Masonry, planks, metal, stone steps, and any surface with handled edges.
- **inputs:** Height/mask; edge detector; wear colour.
- **recipe:** `edge_detect` (Size 9-15, Width 1-3, Threshold 0.3-0.7) -> `bevel`/`dilate` -> `blend2` the wear colour or roughness with the base.
- **params:** edge size 9-15, width 1-3, threshold 0.3-0.7; bevel size 1-4, distance 0.02-0.1; wear coverage 5-20%.
- **drives:** albedo, roughness, metallic, height
- **stylization_notes:** Wear must align with the geometry that created it. Use cavity/curvature to exclude recessed areas; keep coverage sparse.
- **failure_modes:** Wear everywhere; edge mask not aligned with height; white outlines; wear on flat faces.
- **seen_in:** [1215, 2014, 932]
- **validated:** false
