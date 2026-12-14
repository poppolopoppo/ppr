# bedded-sediment

- **effect:** Deposited horizontal beds with internal laminae and truncated bed tops.
- **when_to_use:** Sandstone, limestone, shale, chalk, banded strata, and any sedimentary stack.
- **inputs:** Anisotropic noise; low-frequency bedding mask; optional grain noise.
- **recipe:** `fbm2` with anisotropic scale -> `transform2`/`translate` -> `tones_step` -> `blend2` with a second bed layer -> `warp` by low-frequency fbm2.
- **params:** 3-7 major beds; laminae 3-9 px at 256; fbm2 scale_x 2-8, scale_y 20-60; tones_step width 0.05-0.2; blend2 amount 0.3-0.7.
- **drives:** height, albedo, normal, AO, roughness
- **stylization_notes:** Truncate laminae at bed tops; do not let every layer cross the full tile. Chalk should suppress most relief while keeping faint bedding ghosts.
- **failure_modes:** Bands too regular; laminae cross bed boundaries; vertical bedding; uniform band thickness.
- **seen_in:** [722, 1181, 1590]
- **validation:** fallback renderer; passed gates in sandstone, limestone, shale, chalk
- **validated:** true
