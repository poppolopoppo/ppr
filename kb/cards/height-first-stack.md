# height-first-stack

- **effect:** Build all PBR channels from one shared height field so relief, AO, normal and roughness agree.
- **when_to_use:** Opaque terrain, rock, masonry, bark or any surface where the silhouette and cavity structure must be coherent.
- **inputs:** A periodic height/mask field; optional material-phase masks and a colour ramp.
- **recipe:** `fbm2` or `fbm` -> `blend2` -> `tones` -> `normal_map2` (normal), `occlusion2`/`hbao` (AO), `tones`/`tonality` (roughness), `colorize` (albedo).
- **params:** fbm2 scale 2-16, iterations 3-6, persistence 0.4-0.6; blend2 amount 0.2-0.8; normal_map2 strength 1-5; occlusion2 Radius 1-4, Strength 0.3-1.0; hbao Radius 0.05-0.3, Quality 4-8.
- **drives:** height, normal, AO, albedo, roughness
- **stylization_notes:** The corpus often inserts `invert` immediately before the height port, so check the height-sign convention once per graph. Keep exactly one final height node and feed every derived channel from it.
- **failure_modes:** Independent noise per channel; normal generated from a different height; roughness/darkness used as a substitute for cavities.
- **seen_in:** [950, 1215, 2014, 497]
- **validation:** fallback renderer; passed gates in sandstone, basalt, granite, masonry
- **validated:** true
