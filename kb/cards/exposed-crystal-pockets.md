# exposed-crystal-pockets

- **effect:** Partly buried crystal pockets with planar faces and worn arrises.
- **when_to_use:** Amethyst, quartz, fluorite, gem veins, ice crystals, and crystal-lined cavities.
- **inputs:** Crystal mask; host height; mineral ramp.
- **recipe:** `crystal` (Scale X/Y 4-16) -> `bevel` (size 1-3, distance 0.02-0.08) -> `blend2` with host height; `colorize` violet/white.
- **params:** 2-5 pockets; 15-35% exposed; crystal size 10-50 px; bevel 1-2 px; host coverage 65-85%.
- **drives:** height, normal, albedo, AO, roughness
- **stylization_notes:** Crystals must emerge from a cavity, not sit on top. Keep planar faces and sharp arrises; add internal zoning only in albedo.
- **failure_modes:** Full coverage; crystals pasted on top; no host cavity; rounded blobs instead of facets.
- **seen_in:** [1215, 738, 950]
- **validation:** fallback renderer; passed gates in crystal, uranium_ore
- **validated:** true
