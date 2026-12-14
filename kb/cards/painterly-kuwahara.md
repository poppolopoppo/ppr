# painterly-kuwahara

- **effect:** Edge-preserving painterly abstraction of a noisy source.
- **when_to_use:** Stylized rock, cliffs, bark, foliage, and hand-painted surfaces that need clustered brush-like patches.
- **inputs:** Colour or height source.
- **recipe:** `anisotropic_kuwahara` (Resolution, Size 2-8, Uniformity 0.5-1.5, Sharpness 0.5-2, Eccentricity 0.5-1.5).
- **params:** Size 2-8; Uniformity 0.5-1.5; Sharpness 0.5-2; Eccentricity 0.5-1.5; apply before colour mapping.
- **drives:** albedo, height, normal
- **stylization_notes:** Kuwahara is a finishing filter: it removes noise but also small relief. Apply it to the colour/height source, then re-derive normal/AO.
- **failure_modes:** Plastic smears; height flattened; too much uniformity; filter applied after normal.
- **seen_in:** [1215, 1088, 1093]
- **validated:** false
