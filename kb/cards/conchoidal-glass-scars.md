# conchoidal-glass-scars

- **effect:** Broad curved fracture scars with sharp rims on a glassy body.
- **when_to_use:** Obsidian, flint, bottle glass, glossy crystal, and any vitreous surface.
- **inputs:** Low-frequency cellular/radial mask; bevel/slope blur.
- **recipe:** `crystal` or `voronoi2` -> `bevel` (size 2-6, distance 0.05-0.2) -> `slope_blur2` (Sigma 2-8) -> `invert`/`tones`.
- **params:** 3-8 scars; radius 22-75 px at 256; bevel 2-6 px; keep the body near-black with sharp rim highlights.
- **drives:** height, normal, AO, albedo, roughness
- **stylization_notes:** Scars should be partial arcs, not complete concentric rings. Vary radius and overlap; keep the flat body quiet.
- **failure_modes:** Target rings; radial bullseye; all scars the same size; glossy albedo but no relief.
- **seen_in:** [1215, 950, 1590, 738]
- **validation:** fallback renderer; passed gates in obsidian
- **validated:** true
