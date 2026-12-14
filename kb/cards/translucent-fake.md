# translucent-fake

- **effect:** Fake transmission/translucency with pale value, low roughness, frost/bubble masks and the Material sss flag.
- **when_to_use:** Ice, glass, clear crystals, jelly, and any material that should transmit light.
- **inputs:** Pale colour; bubble/frost mask; low-relief height.
- **recipe:** `crystal`/`voronoi2` bubbles -> `gaussian_blur` -> `blend2` with fbm2 -> `colorize` pale blue/green -> Material `sss` / `flags_transparent`; keep AO low-contrast.
- **params:** albedo value 0.65-0.9; roughness 0.05-0.25; bubble scale 8-32; frost mask 0.2-0.6; height amplitude low.
- **drives:** albedo, normal, roughness, AO; PPR descriptor carries transmission/absorption
- **stylization_notes:** The harvested stylized library has **no explicit transmission or refraction node**. State this clearly: `.ptex` has no transmission channel, so the PPR material descriptor and MAT atlas carry the optical model. Bubbles are a mask, not raised beads.
- **failure_modes:** Baked transparency into albedo; black background; bubbles raised as beads; full-field frost.
- **seen_in:** [1215, 950, 1464]
- **validation:** fallback renderer; passed gates in ice, glass, salt
- **validated:** true
