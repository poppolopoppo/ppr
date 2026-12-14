# scatter-pebbles

- **effect:** Scatter discrete clasts with varied scale/rotation and contact shadows.
- **when_to_use:** Pebbles, rubble, debris, nodules, berries, leaves, and any discrete scatter.
- **inputs:** A single clast shape or atlas; placement mask.
- **recipe:** `splatter` (Count 10-60, Scale X/Y 0.1-0.5, Rnd Rotate 0-180) / `circle_splatter` (Count 6-24, Radius 0.05-0.2, Rings 1-3) / `tiler`.
- **params:** splatter count 10-60; scale 0.1-0.5; rotation 0-180; circle_splatter radius 0.05-0.2, rings 1-3; tiler overlap 2-4.
- **drives:** height, albedo, normal, AO, roughness
- **stylization_notes:** Vary size and burial. A contact shadow/AO ring sells the scatter more than extra colour detail. Avoid uniform grids.
- **failure_modes:** Even distribution; floating pebbles; no contact shadow; all clasts the same size.
- **seen_in:** [950, 111, 2014]
- **validated:** false
