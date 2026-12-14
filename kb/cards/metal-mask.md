# metal-mask

- **effect:** Restrict metallic response to exposed conductor and keep oxide/host dielectric.
- **when_to_use:** Ore veins, native metal, rusted metal, painted metal, and mixed mineral surfaces.
- **inputs:** Conductor ownership mask; constant metal value.
- **recipe:** `uniform_greyscale` (0 or 1) -> `math`/`blend2` with the ownership mask -> Material metallic.
- **params:** metal 1.0 on exposed conductor; 0.0 on host/oxide; coverage 5-25% for ore, 100% only for pure metal; mask aligned with albedo and roughness.
- **drives:** metallic; also affects roughness/albedo ownership
- **stylization_notes:** The mask must agree with the colour: green oxide is not metal. Use the same phase mask for albedo, roughness and metallic where possible.
- **failure_modes:** Full-field metal on ore; oxide counted as metal; mask misaligned by more than 1-2 px; metal without roughness variation.
- **seen_in:** [950, 1215, 146]
- **validation:** fallback renderer; passed gates in copper_ore, iron, uranium_ore
- **validated:** true
