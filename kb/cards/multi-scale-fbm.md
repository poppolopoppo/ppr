# multi-scale-fbm

- **effect:** Layer macro, mid and micro noise without losing the material identity.
- **when_to_use:** Rock, soil, bark, sand, and any surface with structure at several scales.
- **inputs:** Two to four FBM noises at different scales.
- **recipe:** `fbm2` scale 2-4 + `fbm3` scale 8-16 + `fbm4` scale 32-64 -> `blend2` amount 0.3-0.6 each.
- **params:** fbm2 iterations 3-6, persistence 0.4-0.6; fbm3 scale 8-16; fbm4 scale 32-64; blend2 amounts 0.3-0.6.
- **drives:** height, albedo, normal, roughness
- **stylization_notes:** Macro carries the silhouette, mid carries the material, micro only breaks the surface. Keep micro below 10% of height amplitude.
- **failure_modes:** All octaves the same scale; micro detail overwhelms macro; no contrast control; noise soup.
- **seen_in:** [950, 1215, 2014]
- **validation:** fallback renderer; passed gates in sandstone, granite, dirt
- **validated:** true
