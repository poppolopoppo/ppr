# emissive-mask

- **effect:** Confine emission to a spatial footprint instead of making the whole surface glow.
- **when_to_use:** Crystals, uranium ore, magma, lamps, runes, and any emissive inlay.
- **inputs:** Emission footprint mask; emissive colour ramp.
- **recipe:** `edge_detect`/`scratches`/`uniform_greyscale` -> `colorize` hot ramp -> Material emission; combine with a cavity/height mask.
- **params:** coverage 5-30%; emission strength 0.3-2.0; keep albedo readable when emission is off; mask edge 1-2 px.
- **drives:** emission
- **stylization_notes:** Emission is not albedo. Keep the unlit colour in albedo and the glow mask separate. For PPR, the ARH alpha is the mask; descriptor RGB/strength carries the colour.
- **failure_modes:** Whole surface glows; emission equals albedo; no spatial mask; bloom blowout.
- **seen_in:** [1215, 444, 1464]
- **validation:** fallback renderer; passed gates in crystal, uranium_ore, magma
- **validated:** true
