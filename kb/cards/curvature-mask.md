# curvature-mask

- **effect:** Extract convex/concave regions as a reusable mask.
- **when_to_use:** Edge wear, dust, cavity darkening, crystal exposure, and roughness splitting.
- **inputs:** Height map.
- **recipe:** `smooth_curvature2` (Size 9-12, Quality 1-4, Strength 0.5-2, Radius 1-8) -> `tones`/`tonality` -> mask.
- **params:** size 9-12; quality 1-4; strength 0.5-2; radius 1-8; invert for concave/convex choice.
- **drives:** mask for albedo, roughness, AO, metallic
- **stylization_notes:** Curvature is not colour. Keep the raw curvature for masks and only tone-map it when the card needs a visible grey map.
- **failure_modes:** Curvature used as albedo directly; inverted convex/concave; noisy mask; mask exceeds the height features.
- **seen_in:** [1215, 2014, 146]
- **validated:** false
