# sand-ripples

- **effect:** Wind-sorted sand ripples with a soft granular surface.
- **when_to_use:** Sand, dunes, beaches, regolith, and loose granular beds.
- **inputs:** Anisotropic waves; fine grain; low-frequency warp.
- **recipe:** `noise_anisotropic`/`pattern` -> `warp` by low-frequency `fbm2` -> `tones_step` -> `colorize`.
- **params:** 2-4 wave trains; wavelength 18-85 px; grain 1-3 px; warp amount 0.01-0.04; step width 0.03-0.1.
- **drives:** height, albedo, normal, roughness
- **stylization_notes:** Sand should be soft, not a gravel field. Ripples are low-amplitude and should fade in/out; keep grain finer than the ripples.
- **failure_modes:** Gravel instead of sand; regular waves; ripples cross at 90 degrees; uniform colour.
- **seen_in:** [1522, 1807, 1809]
- **validated:** false
