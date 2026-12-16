# PPR — real-time C++ engine with a colony demo

PPR is a real-time C++23 engine built on C++20 modules. Its colony demo drives
the engine through deterministic fixed-step simulation and a dedicated render
lane for interactive frames. The renderer uses a probe-grid radiance cascade
with side-selected probe exclusion to avoid interpolating light across walls.

## Start here

- [Engineering contract](AGENTS.md) and [repository map](codemap.md)
- [Engine](lib/engine/codemap.md), [colony demo](game/codemap.md), and
  [documentation guide](docs/README.md)
- [Build-system skill](.opencode/skills/build-system/SKILL.md) and
  [validation skill](.opencode/skills/validation/SKILL.md)
- [OpenCode V2 setup on a new machine](.opencode/CONFIGURATION.md#linux-bootstrap)

## Screenshots

These captures use the current textured world backgrounds, per-material
surfaces, and HRC lighting.

**Frontier colony interior.** A live frontier room lit by ceiling and wall
lamps: the central doorway, brick bulkheads, and green/red mineral-fluid pools
against the surrounding rock.

![Frontier colony interior](docs/screenshots/frontier-colony-overview.png)

**Frontier lit caverns.** A wider view of the excavated frontier caverns:
emissive seams, lamps, and mineral pools spread through the rock beneath the
surface skyline.

![Lit frontier caverns seen from afar](docs/screenshots/frontier-lit-caverns.png)

The remaining views are from the [authored Lighting Lab](game/codemap.md#authored-lighting-lab).

**Lighting Lab overview.** The authored station rooms, their colored light
spill, and the lab's current textured stone backdrop.

![Lighting Lab overview](docs/screenshots/lighting-lab-overview.png)

**Cornell box.** A ceiling emitter lights a room with red and green side walls,
a floor block, and a suspended block.

![Cornell box with colored walls and a ceiling emitter](docs/screenshots/lighting-lab-cornell-box.png)

**Pillar rings.** The full pillar room: amber, teal, and violet lamps light two
concentric rings of opaque and translucent pillars, with filtered color and
shadows crossing the ring gaps.

![Three lamps surrounded by two rings of pillars](docs/screenshots/lighting-lab-pillar-lamps.png)

**Translucent pile.** A white lamp hangs above stepped rows of amber and cyan
blocks in the pile room.

![White lamp above a stepped pile of translucent blocks](docs/screenshots/lighting-lab-translucent-pile.png)

## Architecture

The right column lists direct engine dependencies. Dependencies point from
consumers to lower-level modules. `engine.app` links neither simulation, physics,
nor matter; the [demo target](game/CMakeLists.txt) links simulation and coordinates
the privately linked physics and GPU matter modules.

| Module | Responsibility | Direct engine dependencies |
|---|---|---|
| [`engine.core`](lib/engine/core/codemap.md) | Memory, containers, concurrency, I/O, configuration, services, HAL | — |
| [`engine.asset`](lib/engine/asset/codemap.md) | Pack indices, typed descriptors, asynchronous asset preparation | core |
| [`engine.math`](lib/engine/math/codemap.md) | Mango math and engine helpers | core |
| [`engine.shader`](lib/engine/shader/codemap.md) | Slang compilation and shader service | core |
| [`engine.rhi`](lib/engine/rhi/codemap.md) | Slang-RHI and projection helpers | core, math, shader |
| [`engine.image`](lib/engine/image/codemap.md) | CPU image assets and texture processing | core, math, asset |
| [`engine.mesh`](lib/engine/mesh/codemap.md) | CPU static mesh assets and import | core, math |
| [`engine.sim`](lib/engine/sim/codemap.md) | Chunk grid, ECS, fixed steps, snapshots, world generation | core, math, asset |
| [`engine.physics`](lib/engine/physics/codemap.md) | Physics scenes and chunk colliders over private Box2D | core, math |
| [`engine.matter`](lib/engine/matter/codemap.md) | Resident GPU particle solver and state publication | core, math, shader, rhi |
| [`engine.app`](lib/engine/app/codemap.md) | Application lifecycle, input, camera, UI, rendering | core, math, shader, rhi, image, mesh |

The main thread owns simulation, input, and UI state and sends owned frame
requests to the [render lane](lib/engine/app/frame/codemap.md) for preparation,
encoding, submission, and presentation. Headless rendering uses the inline path.
The [shader map](assets/shaders/codemap.md) describes the lighting pipeline:
cell-based transport fills the probes, and display reconstruction selects probe
contributions from the receiver's side. The transport and circular-harmonic
surface filters are approximations.

## Build

Use CMake 4.4+, Ninja, and a toolchain that supports C++23 modules and `import std`.
On Linux the Clang presets use Clang/libc++ and the `x64-linux-libcxx` vcpkg
overlay triplet. Set `VCPKG_ROOT` as described in the
[build-system skill](.opencode/skills/build-system/SKILL.md).

```sh
cmake --preset clang-dev
cmake --build --preset clang-dev --target app.game engine.tests.core
ctest --preset clang-dev -R '^engine[.]tests[.]core$'
```

On Windows, run configure, build, and test in an activated x64 Visual Studio 18
Insiders developer shell with MSVC 14.51 or newer. Substitute `msvc-dev` for
`clang-dev` in the commands above. See the
[toolchain guard](cmake/MSVCToolchain.cmake) and
[presets](CMakePresets.json) for release, profiling, and other build variants.

## Demo

See [game design constraints](docs/game-design-constraints.md) for the live
world requirements and simulation goals.

The interactive demo has a seeded colony world, a controllable worker, and
digging, building, and particle tools. Rendered worlds use a 1024×1024 cell
grid; 2048 and 4096 are available for world-generation authoring and preview.
The [game build](game/CMakeLists.txt) stages runtime assets beside the executable.
On Linux, start from that directory:

```sh
cd out/build/clang-dev/game
./app.game --help
./app.game
./app.game --smoke
```

On Windows use `out/build/msvc-dev/game` and `app.game.exe`. `--smoke` runs
headless GPU readback and simulation checks. `--auto-exit=S` (alias `--exit-after`)
requests a graceful exit after a wall-clock duration. `--capture-frame=PATH`
writes the final interactive frame as a PNG during graceful exit. The current
option list comes from [the CLI schema](game/Game.Config.cpp) via `--help`.
See [the game map](game/codemap.md) for workshop, Lighting Lab, and profiling
entry points.

## Tests

Use `ctest --test-dir out/build/<preset> -N` to see the configured inventory.
The table gives exact CTest names: append a dot and each listed suffix to its
prefix; **bare** means the prefix itself is registered.

| Entry prefix | Registered suffixes |
|---|---|
| [`engine.tests.core`](lib/engine/tests/core/CMakeLists.txt) | **bare** |
| [`engine.tests.sim`](lib/engine/tests/sim/CMakeLists.txt) | **bare** |
| [`engine.tests.app`](lib/engine/tests/app/CMakeLists.txt) — application and rendering | `death_lifecycle`, `slow_gates`, `display_window`, `functional_gpu`, `functional_cpu`, `frame_stages`, `frame_fence`, `services_gpu`, `services_window`, `services_cpu`, `gpu_validation`, `post_process`, `reconstruction`, `reconstruction_gpu_validation` |
| [`engine.tests.app`](lib/engine/tests/app/CMakeLists.txt) — lighting | `world_lighting_backend`, `world_lighting_backend_gpu_validation`, `world_lighting_projection`, `world_lighting_projection_gpu_validation`, `world_lighting_scalar`, `world_lighting_scalar_extra`, `world_lighting_scalar_gpu_validation`, `world_lighting_scalar_model_gpu_validation`, `world_lighting_material`, `world_lighting_material_gpu_validation`, `world_lighting_settlement`, `world_lighting_settlement_gpu_validation`, `world_lighting_codec`, `world_lighting_codec_gpu_validation` |
| [`engine.tests.app`](lib/engine/tests/app/CMakeLists.txt) — matter | `matter_fork_gpu`, `matter_calibrated_laws_gpu`, `matter_dense_mixed_gpu`, `matter_snow_convergence_gpu`, `matter_elastic_recovery_diagnostic`, `matter_calibrated_loaded_diagnostic`, `matter_terrain_gpu`, `matter_contact_gpu`, `matter_material_gpu`, `matter_grid_gpu`, `matter_properties_gpu`, `matter_constitutive_gpu`, `matter_schedule_gpu`, `matter_cost_gpu`, `matter_correctness_gpu`, `matter_precision_gpu`, `matter_resident_gpu`, `matter_adapter`, `matter_runtime_gpu`, `matter_runtime_scene_gpu`, `matter_dedicated_gpu` |
| [`engine.tests.asset`](lib/engine/tests/asset/CMakeLists.txt) | `cpu`, `gpu_caches`, `gpu_picture`, `gpu_grid_particles`, `gpu_grid_surface`, `gpu_misc`, `spatial_grid_gpu`, `spatial_grid_gpu_validation`, `spatial_grading_gpu`, `spatial_grading_gpu_validation`, `resident_particles_gpu`, `gpu_validation`, `picture_hdr_gpu_validation`, `picture_spatial_gpu_validation` |
| [`game.tests`](game/CMakeLists.txt) | **bare**, `lighting_lab`, `checkpoint_cpu`, `particle_tools_gpu`, `service_door_gpu`, `element_calibration_gpu`, `matter_edit_gpu`, `matter_coverage_gpu`, `matter_restore_gpu`, `matter_schedule_restore_gpu`, `matter_stall_gpu`, `publication_hold_cpu`, `matter_publication_gpu`, `matter_sand_gpu`, `matter_pressure_gpu`, `matter_pressure_onset_gpu`, `worldgen_preview` |
| [`app.game`](game/CMakeLists.txt) — pack validation | `worldgen_frontier`, `worldgen_hollows`, `worldgen_lighting_lab`, `worldgen_lighting_showcase` |

Core and simulation tests do not require GLFW. The routine `clang-dev` and
`msvc-dev` test presets omit debug-layer validation, long-horizon gates, and
diagnostics. Use `clang-dev-gpu` or `msvc-dev-gpu` for GPU validation, and
`clang-dev-long` or `msvc-long` for the long-horizon gates. See the
[validation skill](.opencode/skills/validation/SKILL.md) for host requirements
and focused runs.

## Scope and contribution

The colony demo exercises the engine and its authoring tools; it is not a
released game. Follow [AGENTS.md](AGENTS.md) and the owning subsystem map when
changing behavior. Plans are design input, not proof of implementation.

MIT license: [LICENSE](LICENSE).
