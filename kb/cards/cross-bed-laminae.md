# cross-bed-laminae

- **effect:** Fine oblique laminae inside a larger bed, with erosion/truncation at the top.
- **when_to_use:** Sandstone, dune sand, tidal sediment, and any material needing directional deposition.
- **inputs:** Anisotropic fine noise; a bed mask; a warp field.
- **recipe:** `noise_anisotropic` (scale_x 8-24, scale_y 128-512) -> `warp` by `fbm2` -> `tones_step` -> `blend2` into the bed stack.
- **params:** noise_anisotropic scale_x 8-24, scale_y 128-512, smoothness 0.3-0.8; warp amount 0.02-0.08; tones_step width 0.03-0.12.
- **drives:** height, albedo, normal, roughness
- **stylization_notes:** The fine direction should change phase at each bed. Use a low-frequency warp to bend laminae, not to destroy them.
- **failure_modes:** Laminae run across the whole tile; no truncation; the grain is the same scale as the beds.
- **seen_in:** [722, 1181, 497]
- **validation:** fallback renderer; passed gates in sandstone
- **validated:** true
