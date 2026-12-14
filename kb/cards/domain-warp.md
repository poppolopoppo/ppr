# domain-warp

- **effect:** Bend a pattern with a second noise field to remove procedural straightness.
- **when_to_use:** Rock, bark, fabric, water, smoke, and any pattern that looks too regular.
- **inputs:** Pattern; low-frequency warp field.
- **recipe:** `fbm2` -> `warp` -> `warp` again with a different scale; optional `multi_warp` for iterative warping.
- **params:** warp Amount 0.02-0.15; Epsilon 0.02-0.1; multi_warp Grid size 9-11, Intensity 0.1-0.5, Quality 2-8.
- **drives:** height, albedo, normal, roughness
- **stylization_notes:** Warp the height before deriving normal/AO. Two small warps read more naturally than one huge warp.
- **failure_modes:** Mud; over-warp; non-periodic field; warp applied after normal generation.
- **seen_in:** [111, 950, 1215]
- **validation:** fallback renderer; passed gates in sandstone, gneiss, water
- **validated:** true
