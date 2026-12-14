# Live Lighting Lab reproducer — high drop over a splitter

**Purpose:** reproduce the reported water crest-bridge holes and magma
thread/filament separation through the production app, with the live particle
rows and the production P1 frame captured at the same state.

**Branch:** `fb816633` plus the uncommitted reproducer changes in `repro.diff`.
**Host:** Linux/Vulkan. Windows/D3D12 unrun.

## Scenario

New diagnostic profile `lighting_lab_repro` (copy of `lighting_lab`):

- water and magma blocks are seeded 16 cells above the pool (`origin_y = basin.y + 18`);
- an 8×2 solid `lab_seal` splitter sits at `basin.y + 12` under each block;
- the camera focuses the two liquid basins (220-cell plane, centre `(260, 72)`);
- the app runs unpaused at 3x; the final-frame capture also writes
  `<capture>.pprbasin`, a live `MatterState` dump (physical records).

## Command

```bash
out/build/clang-dev/game/app.game \
  --display.width 1280 --display.height 720 \
  --worldgen-profile lighting_lab_repro \
  --auto-exit 40 --capture-frame /tmp/opencode/repro16.png \
  --no-focus-throttle
# focus the window after startup; the capture and .pprbasin are written at exit
```

The app is deterministic (seed 42). The 1 s and 3 s captures were made with
`--auto-exit 40` and `--auto-exit 130` at 3x.

## Captured artifacts

- `repro-water-1s.png` (production P1 frame, ~1 s sim)
- `repro-1s.pprbasin` (live rows at the same state)
- `repro-3s.png`, `repro-3s.pprbasin` (~3 s sim)
- `metrics.txt`, `metrics.json` (probe/void/spacing analyzer output)

## Metrics (native cell units; probe pitch 0.5, radius 0.375)

| state | family | components | detached probe cells | void area | largest void | NN mean | NN max |
|---|---|---|---:|---:|---:|---:|---:|
| 1 s | water | 20 | 75 | 85.0 | 10.0 | 0.310 | 1.729 |
| 1 s | magma | 1 | 0 | 13.0 | 1.25 | 0.374 | 0.644 |
| 3 s | water | 12 | 44 | 91.75 | 4.75 | 0.301 | 1.224 |
| 3 s | magma | 2 | 16 | 35.25 | 1.25 | 0.330 | 0.761 |

The production frame at 1 s shows the water surface peeled into a high crest
with a dark region beneath it, and the magma pool with a central hole.

## Exact files in the reproduction path

- `game/colony/WorldGen.LightingLab.cpp` — repro seeding/splitter
- `game/Game.Application.cpp` — focused repro camera, unpause/3x, live-matter dump
- `game/colony/ColonyDriver.cppm` — diagnostic-only live row view
- Solver: `assets/shaders/pbmpm/solver.slang`, `assets/shaders/pbmpm/fork_core.slang`,
  `assets/shaders/pbmpm/liquid_spacing.slang`, `assets/shaders/pbmpm/sparse_grid.slang`
- Presentation: `assets/shaders/grid_particle_prepare.slang`, `assets/shaders/grid_tiles.slang`
- `game/colony/MatterRuntime.cpp` — family/calibration mapping

## Known limits

- This is a diagnostic profile, not the shipped lab.
- The dump is the live GPU-side row mirror (positions/materials/volume/mass); it
  does not include the per-row deformation gradient.
- No staged terrain/occluder in the dump; the renderer is the production app.
- Windows/D3D12 is unrun.
