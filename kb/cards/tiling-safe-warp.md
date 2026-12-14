# tiling-safe-warp

- **effect:** Warp detail without breaking the 4 m tile seam.
- **when_to_use:** Every procedural material. Use whenever a warp or offset could sample outside the tile.
- **inputs:** Periodic source; periodic warp field.
- **recipe:** `fbm2` (periodic) -> `warp` (Amount 0.02-0.15, Epsilon 0.02-0.1) or `multi_warp` (Grid size 9-11, Intensity 0.1-0.5, Quality 2-8).
- **params:** warp amount 0.02-0.15; epsilon 0.02-0.1; multi_warp grid 9-11, intensity 0.1-0.5, quality 2-8.
- **drives:** height, albedo, normal, roughness
- **stylization_notes:** Use toroidal noise and keep the warp field the same period as the source. Check a 3×3 repeat, not just the tile edge.
- **failure_modes:** Non-periodic noise; warp samples outside the tile; seam at the border; clamp streaks.
- **seen_in:** [111, 950, 1215, 2014]
- **validation:** fallback renderer; passed gates in sandstone, gneiss, water
- **validated:** true
