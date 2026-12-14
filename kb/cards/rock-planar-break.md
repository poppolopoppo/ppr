# rock-planar-break

- **effect:** Planar breaks and fractured rock faces with sharp ledges.
- **when_to_use:** Cliffs, bedrock, quarried stone, and blocky rock outcrops.
- **inputs:** Low-frequency break mask; edge detector; HBAO.
- **recipe:** `edge_detect` -> `bevel` -> `hbao`/`occlusion2`; blend with `fbm2` grain.
- **params:** break spacing 40-130 px; bevel 1-4 px; HBAO radius 0.05-0.25, intensity 0.5-2; grain scale 8-32.
- **drives:** height, normal, AO, albedo, roughness
- **stylization_notes:** Breaks should terminate and change direction. Keep the face planes quiet and put the detail at the ledges.
- **failure_modes:** Cracks uniform; no displacement; AO too dark; every plane the same size.
- **seen_in:** [1215, 497, 498]
- **validation:** fallback renderer; passed gates in basalt, bedrock
- **validated:** true
