# vesicular-pumice

- **effect:** Merged stretched vesicles, broken septa and a rough pale body.
- **when_to_use:** Pumice, scoria, foamed slag, sponge, and porous volcanic rock.
- **inputs:** Cellular holes; blur; fbm body.
- **recipe:** `voronoi2`/`crystal` -> `invert` -> `gaussian_blur` (param1 2-6) -> `blend2` with fbm2 -> `bevel`.
- **params:** voids 2-20 px; overlap/merge 30-50%; bevel 1-2 px; body fbm2 scale 8-24.
- **drives:** height, normal, AO, roughness, albedo
- **stylization_notes:** Holes need depth variation and broken walls. Cluster them; isolated black ovals read as polka dots.
- **failure_modes:** Black dots; isolated holes; uniform void size; no wall thickness variation.
- **seen_in:** [1215, 950, 1181]
- **validation:** fallback renderer; passed gates in pumice
- **validated:** true
