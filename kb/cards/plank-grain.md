# plank-grain

- **effect:** Wood planks with anisotropic grain, joints and worn edges.
- **when_to_use:** Wooden planks, floors, crates, beams, bark planks, and trim sheets.
- **inputs:** Plank pattern; anisotropic grain; warp.
- **recipe:** `bricks`/`bricks3` -> `noise_anisotropic` (scale_x 8-32, scale_y 128-512) -> `warp` -> `colorize`.
- **params:** plank rows 4-8; grain scale_x 8-32, scale_y 128-512; warp amount 0.01-0.05; joint bevel 0.02-0.05.
- **drives:** albedo, height, normal, roughness, AO
- **stylization_notes:** Grain must follow the plank direction and stop at joints. Add knots as sparse `splatter` or `shape` instances, not as global noise.
- **failure_modes:** Grain crosses joints; planks without grain; uniform colour; knots everywhere.
- **seen_in:** [129, 618, 1937]
- **validated:** false
