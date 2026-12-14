# roughness-from-mask

- **effect:** Drive roughness from phase masks and micro-height instead of a flat scalar.
- **when_to_use:** Every material with more than one phase: host/vein, dry/wet, stone/metal, clear/frost.
- **inputs:** Phase mask or height; tones/tonality curve.
- **recipe:** mask/height -> `tones` (in_min/in_mid/in_max, out_min/out_max) or `tonality` curve -> Material roughness; optional `math` remap.
- **params:** output range 0.15-0.95; phase ratio 1:0.35-0.65; keep values off 0 and 1; micro variation ±3-7% on powders.
- **drives:** roughness
- **stylization_notes:** The runtime divides by the surface tail mean, so the map is relative. Keep a non-constant map and check the decoded effective roughness, not the authored scalar.
- **failure_modes:** Constant roughness; roughness copied from albedo; clipping at 0/1; phase contrast too weak at 64 px.
- **seen_in:** [950, 1215, 2014]
- **validation:** fallback renderer; passed gates in sandstone, copper_ore, slime
- **validated:** true
