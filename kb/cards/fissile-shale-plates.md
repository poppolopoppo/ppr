# fissile-shale-plates

- **effect:** Thin, sharp shale leaves and lips with anisotropic relief.
- **when_to_use:** Shale, slate, schist, papery bark, or any fissile layered surface.
- **inputs:** Strongly anisotropic noise; edge/bevel filter.
- **recipe:** `noise_anisotropic` (scale_x 16-64, scale_y 2-4) -> `tones_step` -> `bevel` (size 1-3, distance 0.02-0.08) -> `slope_blur2` (Sigma 2-6).
- **params:** plate thickness 2-6 px; lip length 15-50 px; bevel size 1-3; slope_blur2 Sigma 2-6.
- **drives:** height, normal, AO, roughness, albedo
- **stylization_notes:** The plates must separate, not just change colour. Vary lip length and break some edges; a uniform corrugation reads as corduroy.
- **failure_modes:** Smooth slate; plates without separation; bevel so wide the edges melt; no debris between leaves.
- **seen_in:** [1181, 1590, 722]
- **validation:** fallback renderer; passed gates in shale
- **validated:** true
