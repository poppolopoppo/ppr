# bark-directional

- **effect:** Vertical bark grooves, plates and lenticels with directional flow.
- **when_to_use:** Tree bark, logs, roots, and rough fibrous surfaces.
- **inputs:** Directional noise; warp; slope blur.
- **recipe:** `fbm4` (scale_x 4-16, scale_y 32-128) -> `directional_warp` (Angle -90..90, Strength 0.1-0.4) -> `slope_blur2` (Sigma 2-8) -> `colorize`.
- **params:** groove width 2-8 px; plate length 30-120 px; direction -90..90; slope blur Sigma 2-8; knots sparse.
- **drives:** height, albedo, normal, roughness, AO
- **stylization_notes:** Bark is directional but not parallel: bend the grooves, break some plates, and add knots as local disruptions.
- **failure_modes:** Straight grooves; no knots; over-blurred; all plates the same length.
- **seen_in:** [2014]
- **validated:** false
