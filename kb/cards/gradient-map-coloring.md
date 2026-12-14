# gradient-map-coloring

- **effect:** Map a grayscale structure or mask to a controlled colour ramp instead of painting full-colour texture.
- **when_to_use:** Any stylized material that needs a limited palette, phase colour, or hue variation without losing structure.
- **inputs:** Grayscale height/mask; a 3-5 stop gradient; optional HSV variation layer.
- **recipe:** `fbm2`/`shape`/`dirt` -> `colorize` -> `adjust_hsv`; use the same mask to drive roughness or AO where the phases differ.
- **params:** gradient 3-5 stops; interpolation 1-2; adjust_hsv hue -0.1..0.1, saturation 0.8-1.3, value 0.9-1.2.
- **drives:** albedo; reusable as a phase mask
- **stylization_notes:** `colorize` appears in 198 of 210 graphs. The ramp is the material identity: keep one ramp per material family and vary the structure, not the rainbow.
- **failure_modes:** Rainbow ramps on every material; colorizing before the height is final; hue shifts that destroy recognition at 32 px.
- **seen_in:** [129, 111, 950, 2014, 1181]
- **validation:** fallback renderer; passed gates in sandstone, gneiss, crystal, masonry
- **validated:** true
