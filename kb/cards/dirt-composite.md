# dirt-composite

- **effect:** Friable soil with aggregates, roots and small voids.
- **when_to_use:** Dirt, soil, regolith, mud, compost, and loose ground cover.
- **inputs:** Dirt generator; fbm detail; colour ramp.
- **recipe:** `dirt` (Type, Scale 2-8) -> `fbm3` -> `blend2` -> `colorize`.
- **params:** dirt scale 2-8; fbm3 scale 8-24; blend2 amount 0.3-0.6; aggregate size 3-12 px; root fibres sparse.
- **drives:** height, albedo, normal, roughness
- **stylization_notes:** Dirt is loose and matte, with irregular aggregates and root fibres. Keep it distinct from clay (smooth shear) and gravel (large clasts).
- **failure_modes:** Gravel instead of soil; too much high-frequency; uniform tint; no voids.
- **seen_in:** [405, 615, 2014]
- **validation:** fallback renderer; passed gates in dirt
- **validated:** true
