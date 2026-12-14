# directional-streaks

- **effect:** Pull detail into directional strokes for bark, wood, cloth or flow.
- **when_to_use:** Bark, wood, brushed metal, fabric, hair/fur, lava flow, and water streaks.
- **inputs:** Source noise; direction field; slope-aware blur.
- **recipe:** `directional_warp` (Angle 0-180, Strength 0.1-0.5) -> `noise_anisotropic` -> `slope_blur2` (Sigma 2-8).
- **params:** direction angle -180..180; strength 0.1-0.5; noise scale_x 8-32, scale_y 128-512; slope blur Sigma 2-8.
- **drives:** height, albedo, normal, roughness
- **stylization_notes:** Use a low-frequency angle map when the flow bends. Keep some cross-break so the surface does not read as combed hair.
- **failure_modes:** Combing; all strokes the same direction; no cross-break; blur kills the grain.
- **seen_in:** [2014, 1405, 1500]
- **validated:** false
