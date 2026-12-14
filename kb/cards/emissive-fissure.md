# emissive-fissure

- **effect:** Hot glow confined to cracks and exposed melt.
- **when_to_use:** Magma, lava, scorched ground, energy veins, and damaged emitters.
- **inputs:** Crack mask; hot colour ramp; cavity mask.
- **recipe:** `edge_detect`/`scratches` -> `tones_step` -> `colorize` hot ramp -> Material emission; combine with cavity/height mask.
- **params:** crack coverage 5-20%; ramp black -> deep red -> orange -> yellow; step width 0.05-0.2; emission strength 0.5-2.0.
- **drives:** emission, albedo, roughness
- **stylization_notes:** The crust stays dark and rough; only the exposed fissure glows. Use the same mask to lower roughness slightly in the hot channel.
- **failure_modes:** Whole rock glows; emission mask equals albedo; bloom blowout; no dark crust.
- **seen_in:** [444, 1215, 1464]
- **validation:** fallback renderer; passed gates in magma
- **validated:** true
