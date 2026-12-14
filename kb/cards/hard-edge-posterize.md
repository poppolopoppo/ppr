# hard-edge-posterize

- **effect:** Snap values into a few hard steps for a painted/cel look.
- **when_to_use:** Stylized rock planes, tiles, toon materials, and any surface needing graphic separation.
- **inputs:** Height or mask.
- **recipe:** `tones_step` (Value 0.3-0.7, Width 0.05-0.2) or `quantize` (Steps 3-8).
- **params:** tones_step value 0.3-0.7, width 0.05-0.2; quantize steps 3-8.
- **drives:** albedo, height, mask; avoid on normal/roughness unless intentional
- **stylization_notes:** Posterize the mask before colour mapping and bevel, not the normal. A little blur after the step keeps the edge from aliasing.
- **failure_modes:** Banding; all detail lost; posterization applied to normal; steps too many to read.
- **seen_in:** [950, 2014, 367]
- **validation:** fallback renderer; passed gates in salt, limestone
- **validated:** true
