# water-ripples

- **effect:** Low intersecting ripples and caustic crests for a stylized liquid surface.
- **when_to_use:** Water, brine, oil, slime, and other liquid particle surfaces.
- **inputs:** Wave trains; foam/caustic mask; colour ramp.
- **recipe:** `pattern` (X/Y waves) -> `warp` -> `voronoi2` foam -> `colorize`; keep normal amplitude low.
- **params:** 2-4 wave trains; wavelength 18-85 px; warp amount 0.01-0.05; normal strength 1-3; foam coverage 5-15%.
- **drives:** albedo, normal, roughness (and descriptor optics)
- **stylization_notes:** Water is a particle surface in PPR: use colour + normal only. Keep the normal low-amplitude and avoid a tiled pavement; break waves with a slow warp.
- **failure_modes:** Tiled pavement; embossed gas edges; no caustic contrast; normal too strong.
- **seen_in:** [487, 1464, 667]
- **validation:** fallback renderer; passed gates in water
- **validated:** true
