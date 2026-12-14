# folded-gneiss-ribbons

- **effect:** Folded quartz/feldspar ribbons with dark mica partings.
- **when_to_use:** Gneiss, migmatite, banded metamorphic rock, and folded layered materials.
- **inputs:** Directional bands; warp field; mineral ramp.
- **recipe:** `directional_warp` (angle 0-180, strength 0.1-0.4) -> `transform2` (scale_x 2-6, scale_y 0.5-1.5) -> `colorize`.
- **params:** ribbon width 3-12 px; fold amplitude 12-40 px; 2-5 ribbons; mica partings 1-3 px.
- **drives:** albedo, height, normal, roughness
- **stylization_notes:** The fold must be visible in the height, not only the colour. Displace the ribbon boundaries and let the mica follow the fold.
- **failure_modes:** Straight stripes; no fold; ribbons cross without displacement; all bands the same width.
- **seen_in:** [1405, 2014, 1215]
- **validation:** fallback renderer; passed gates in gneiss
- **validated:** true
