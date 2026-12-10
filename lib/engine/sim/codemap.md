# lib/engine/sim/

Named descriptor addition: `Sim.Asset.cppm/.cpp` (`:asset`) owns phase/density
Elements, Material-to-Element composition, distinct typed asset IDs, versioned
wrappers over existing numeric schemas, explicit World palettes and the
definition-only Element catalog. Numeric payload references remain world-local
semantic aliases; palette asset references use checked pack identity. Existing
numeric compiler inputs and cell Material IDs retain their current meaning.

`Sim.Element.cppm` (`:element`) declares the physical Element descriptor and
its authoritative phase/density domains. The flattened numeric Material schema,
typed composition and numeric safety validation reuse those domains. Material
owns the shared representation domain. The lower partition imports numeric
matter vocabulary from `:worldgen.plan`, never `:worldgen.definition`, so the
definition/asset dependency graph stays acyclic and flattened layouts/schema
ordering remain unchanged.

`compileDefinition` and `compileRecipe` accept exact explicit global bindings;
the convenience overloads generate lexical bindings and use the same lowering
path. Numeric emission follows authored contiguous IDs/indices, while semantic
aliases continue to determine RNG keys. Rule and marker maps remain derived
from their owners. The binding-aware definition fingerprint includes global
alias-to-number maps without binding-vector order. `sim/asset_bindings` covers
ordering, malformed membership/domains and owner-map rejection.

## Responsibility

`engine.sim` owns deterministic, renderer-independent simulation state for the chunk world: the
per-world square cell grid, the fixed-timestep tick driver plus declared system order, the snapshot
(save/load) contract, and the ECS registry/views substrate. The game already integrates this state with rendering
through owned simulation packets; the sim module itself has no renderer or script-engine dependency.
  `:footprint` supplies the pointer-free ECS body vocabulary `BodyState` and
  `BodyDefinition` without importing physics.

## Design

`:particles` keeps static seed validation separate from moving-record admission.
`validateMovingMatterParticles`/`MatterParticleState::restoreMoving` preserve IDs,
catalog phase and physical-ledger checks while allowing overlapping current cells,
detached terrain solids with their original material ID, and closed upper world
endpoints assigned to the final presentation chunk without moving the particle.

- Partitioned umbrella: `Sim.cppm` re-exports `:chunk_grid`, `:ecs`, `:footprint`, `:snapshot`, `:tick`, `:worldgen`, and `:particles` (snapshot before tick per Sim.cppm:5-10).
World edge is explicit per `ChunkGrid`, `GenerationRecipe` and
`GenerationCompileParameters`: supported edges are 1024, 2048 and 4096 cells,
defaulting to 4096. Chunk size stays 128. Maximum constants and stride-32 chunk
IDs remain stable addressing vocabulary; instance `contains`, `edge`,
`chunksPerEdge` and `chunkCount` define active bounds. Generation traverses only
active chunks. Authored horizontal layout dimensions retain their physical metre scale at every
extent: site spacing, boundary warp, biome distance minima and feature spacing
stay fixed. Biome distance maxima clamp to twice the selected world width.
Authored start coordinates, surface elevation/amplitude and start depth scale
with edge length to remain in frame; start depth has a lower bound that clears
the unchanged starting reservation, worst surface variation and physical
clearance. Depth composition bands remain normalized, so their physical heights
shrink on compact maps while bed periods and field frequencies stay fixed.
Canonical subsurface/biome validation still rejects infeasible profiles;
bedrock and actor dimensions remain physical quantities.
Global worm/blob populations and connection anchor/link/well/branch counts scale
by selected area, rounding positive populations up; zero remains zero. Required
biome occurrences, feature minima/maxima and total site budgets scale by area
with nearest-integer rounding. The start biome always consumes one site; site
budgets are floored at the mandatory total, and an authored nonzero feature
maximum retains a quota of at least one instance. Small maps can lack biomes:
absent-biome deposits and worms are skipped, optional feature failures record
omissions, and a present biome with an empty deposit region still fails.
Layout candidates must be eligible for a biome before admission. An explicit
bounded `m_site_candidate_limit` can preserve a larger spatial candidate pool
for requirement matching before retention; zero uses `m_max_sites` for numeric
callers. Lowered compact profiles use the scaled maximum as their candidate
limit. Retention rebuilds bins and preserves required labels before weighted
optional assignment.
Snapshot version 5 stores world edge after version, rejects unsupported edges
and inactive stable chunk IDs, and refuses cross-size application before mutation.
Particle validation accepts an explicit edge; moving endpoints remain closed at
the selected upper bound and map to its final active chunk.

- `:chunk_grid` holds the geometry vocabulary (`kChunkEdge`=128, `kChunksPerEdge`=32,
  `kWorldEdge`=4096, `kChunkCount`=1024, `kCellsPerChunk`=16384), the `GlobalCellPos`/`ChunkPos`/
  `LocalCellPos` strong coordinate types with constexpr converters (`chunkOf`, `localOf`,
  `globalOf`, `chunkIndexOf`), the content-free `Cell` (`m_element` + `m_temperature`), and
  `ChunkGrid`. Grid metadata (dirty flag + `EChunkActivity` + inclusive dirty
  box) exists for every chunk from construction; cell payloads materialize on first write (`setCell`/`markDirty`/`setCells`) and are never
  evicted in phase 1, so residency is monotonic and **dirty ⇒ resident**. A non-resident chunk
  reads back as `Cell{}`. `ChunkPos` arguments are programmer invariants (`PPR_ASSERT`);
  `GlobalCellPos` is validated operationally (`result_out_of_range`, `invalid_argument` for
  non-finite temperature). `setCell` sets the box on first write in a clean chunk, then grows it
  (`DirtyBounds`, superset semantics; clean chunks have no bounds via `dirtyBounds()`)
  (Sim.ChunkGrid.cpp:32-43); `markDirty` sets the full-chunk
  box; `clearDirty`/`clearAllDirty` write 0,0,0,0 and rely on `m_dirty==false` for
ullopt`
  (Sim.ChunkGrid.cpp:147-166,198-209); `setCells` is the bulk whole-chunk
  writer (`Array&&` adopt overload: validated move-adoption with no copy; pre-materialization is the caller's duty for concurrent use). `markDirty` returns void because
  allocation failure follows the engine allocator contract. `dirtyChunks()`/
  `activeDirtyChunks()` list dirty chunks row-major (the latter restricted to
  `EChunkActivity::active`); `residentCells()` borrows a resident payload.
- `:ecs` (registry + views + snapshot dump/restore surface) holds
  `Entity` (slot index + generation; `static_assert` standard-layout, trivially copyable,
  `sizeof == 8`; a handle is valid while `m_generation != 0` and orders slot-first),
  `ComponentMask`/`ComponentId`/`kMaxComponents` (=64, one 64-bit word), `ecs::errc`
  (`too_many_components` is the partition's only error code, plus `error_category()`/
  `make_error_code()` and `std::is_error_code_enum`), `Registry`, and `View`. `Registry` keeps
  a slot table (LIFO free list; `create()` recycles with the generation `destroy` bumped it to
  and fresh slots start at generation 1, 0 is never issued) and one dense SoA `Column` per
  registered component (`Array<std::byte> m_values` + `Array<Entity> m_owners` +
  `Array<u32> m_rows` reverse lookup + `m_stride`): `destroy` swap-removes the entity from
  every held column (tail row moves into the hole, the moved entity's reverse lookup follows),
  clears the mask, bumps the generation, and recycles; `remove<T>` does the same for one
  column and returns `false` for expected absence (unregistered type, dead/stale handle, or
  entity that does not hold `T`), as do `get<T>` (
ullptr`) and `mask` (empty). Components are
  raw-copied bytes gated by `static_assert` (trivially copyable and `alignof(T) <=
  alignof(std::max_align_t)`); `registerComponent<T>()` is idempotent and fail-closes with
   `too_many_components` at 64. `clear()` empties slots and rows but retains column registration;
    `dump()` captures slot generations/alive flags, head-to-tail free-slot allocation order, and
    id/stride/owner/byte columns; `restore()` validates layouts and complete, unique dead-slot
    coverage before replacing slots/rows and the LIFO free list. `View<RegistryT, Cs...>` is a zero-allocation range: forward
  `begin`/`end` iterators yielding `std::tuple<Entity, Cs&...>` (const `Cs&` for a const
  registry) in ascending slot index order, an unregistered requested type empties the whole
  view, and "no structural mutation while iterating" is a documented precondition with no
  version enforcement. Single-threaded by contract — no locks, no synchronization.
- `:tick` holds `FixedTimestep` (explicit period/slice budget, `alpha()` clamped to [0,1],
  `advance()` → `Expected<TickReport>`, negative elapsed → `invalid_argument`) with
  `EOverrunPolicy::clamp` (drops the excess whole slices) vs `defer` (keeps them as backlog) and
  an owning `OverrunHook` (`std23::move_only_function`) fired once per overrunning advance. It
  also holds `StepRegistry`: ordered named steps whose `declare(name, after)` accepts forward
  references (pending placeholders occupy their id) and is validated **before** anything is
  committed — empty/duplicate name → `std::errc::invalid_argument`, self-reference or cycle
  (back-edge) → `std::errc::resource_deadlock_would_occur`, leaving `m_steps`/`m_order` untouched. `order()` is a
   stable Kahn result (lowest id first), listing declared steps only. `addSystem` fail-closes with
   `invalid_argument` on unknown id/pending/empty fn/rebind (Sim.Tick.cpp:140-147, Sim.Tick.cppm:115-117).
   `runSystems` refuses an unbound declared step before invoking any system and executes bound steps in that order.
- `:snapshot` holds `kSnapshotVersion` (=5), `sim::errc` (+ `error_category()`/`make_error_code()`
  and `std::is_error_code_enum` — same shape as `image::errc`), `RngStream`, `ChunkDelta`
  (rect-scoped run of `m_width * m_height` cells, row-major over the w x h rect at local
  (`m_x`, `m_y`)), `BodyRecord` (:63-80), `BodiesSection` (:82-90), `Snapshot`, and
  `capture`/`apply`/`save`/`load` plus exported `restore()` (Sim.Snapshot.cppm:121).
  ECS section vocabulary (`EcsSection`/`EcsColumnData`, Sim.Ecs.cppm:117-134) lives in `:ecs`.
  A file-local `validate()` gate is
    shared by save/load/apply/restore: version agreement, chunk index bounds, rect bounds
    (non-empty, inside the chunk) with `m_cells.size() == m_width * m_height`, duplicate
    chunk indices (fail-closed — never resolved last-wins), finite temperatures, and ECS section validity
    (including exact free-slot allocation order with no live, duplicate, or missing dead slots).
  `validateBodies` requires finite state, strictly ascending slots, generation match,
  alive-required, records<=slot_count (Sim.Snapshot.cpp:165-195,242).
  `apply` validates the whole snapshot before touching the grid and writes only the rect cells
  (untouched cells keep content and dirty state); `load` returns `truncated` for 0-3 byte input
  before the version compare (Sim.Snapshot.cpp:453-460), then `version_mismatch`, then short reads
  (→ `truncated`), then malformed counts,
  out-of-range chunk indices, rect overflows, trailing bytes, duplicate chunk indices and non-finite temperatures
  (→ `invalid_payload`).
  `save`/`load` are little-endian: `u32 version`, `u32 world_edge`, `u64 seed`, `u32 delta_count`, per delta
  `u32 chunk` + `u32 x` + `u32 y` + `u32 width` + `u32 height` + cells as `u16 element` + `u32` temperature bit pattern, then
    `u32 stream_count` and per stream `u32 system` + `u64 state`; v4 appends ECS version,
    slot count, per-slot generation/alive, free count + head-to-tail `u32` free indices,
     column count, and per-column id/stride/owner rows/raw bytes, then bodies
     version (`u32`), replay cursor (`u64` fixed ticks), body count (`u32`) and
     sorted rows (`u32` slot, `u32` generation, six LE `f32` bit patterns, `u8`
     awake — capture always writes `m_awake=true` (Sim.Snapshot.cpp:303), patched later by driver
     (ColonyDriver.cpp:1388-1398)). ECS already round-trips slot generations and head-to-tail free order.
     Runtime body IDs never serialize. Bodies are captured from the registered
     `BodyState` column of the dumped ECS section (sorted by slot index, not via views)
     and checked against ECS rows before registry replacement.
     The replay cursor needs original creation order/definitions, chains and
     deterministic tick inputs supplied by the caller; values alone do not
     resume Box2D solver caches.
   Reserve capacity is bounded by remaining payload bytes before allocation.

- `:worldgen` declares borrowed execution dependencies and progress stages.
  Numeric plans drive production generation; explicit legacy game fixtures live
  outside this library.

- `:worldgen.plan` owns validated numeric recipes, compiled fields and isolated
  integer random streams. Game content names and files stay outside sim.
- `:worldgen.definition` is the **Slice 1a: canonical definition** seam: owned,
  file-neutral keyed materials/noise fields, 64 biomes, features and profiles, recursive core config
  descriptors, semantic/reference validation, deterministic numeric fragment compilation,
  and shared `SemanticFingerprint` (definition schema version 2). `NoiseFieldDesc::describe()` owns
  the canonical noise schema; compiled noise remains move-only and is created only
  by the numeric plan compiler. The fragment is not a validated world.
- Generic dispatch restored; the known MSVC `fbt-resolve` ICE is user-owned.
- `validateGenerationHalo` validates maxima over ALL supplied recipe biomes,
  with deterministic contributor paths, separate numeric per-pass caps and the 58-cell aggregate bound.
  Game's `decodeWorldGenDefinition` adds required file envelope version 2 and
  source locations. `compileRecipe` resolves profile-owned rules and references
  through canonical bindings; appearance and pack documents remain game-owned.
  Generator algorithm version 10 marks a new generated-world baseline;
  the checkpoint envelope remains at version 10 and the sim snapshot at version 5.
  Semantic identity uses textual variant tags, explicit presence, sorted keys
  and reference domains/owner paths; assigned IDs and storage indices are excluded.
- `:worldgen.layout` owns macro sites and their spatial lookup; required biome
  assignment and start-reservation lookup precede chunk evaluation.
- `:worldgen.geometry` derives bounded feature reservations, worm segments and
  deterministic traversal-room connections. Start and sealed-pocket reservations
  are excluded from room anchors; sealed markers take precedence over room markers.
- `:worldgen.raster` indexes geometry by intersecting chunk and evaluates terrain,
  temperature, host-only deposits, caves and ordered template operations in global
  coordinates. `rasterizeGenerationTerrain` returns an owned candidate grid using
  an injected scheduler/context and drains every accepted task before returning.
  The matter and start partitions resolve bounded disjoint fills with contour-clipped
  volume/mass and validate supported actor-footprint routes and exposed resources.
  The result partition orchestrates the full numeric pipeline with an injected
  clock, final terrain validation and canonical terrain/metadata checksums.
  Production game sessions publish independently owned numeric worlds.

- `:particles` owns bounded immutable chunk batches of persistent static matter
  records, canonical seed allocation, identity/physical validation and local
  point-occupancy terrain-edit candidates. Regions may author a 1- or 2-cell-edge
  subdivision; the ordinary builder emits the row-major cell/sub-cell column and
  admits it through overlapping moving-particle validation. It depends only on
  core/math/numeric worldgen; renderer payloads and checkpoint envelopes stay in
  game.

## Flow

Game-specific simulation systems stay outside this module: a driver advances
 `FixedTimestep`, runs the bound steps strictly in `StepRegistry::order()` (or runs none if any
 declared step is unbound), writes cells through `ChunkGrid`,
and `capture` → `save` for a checkpoint (`load` → `apply` restores grid deltas;
`restore(registry, snapshot)` replaces ECS state when matching components are registered).
`capture(grid, registry, seed)` includes ECS state. `capture` is purely
observational — it lists the currently dirty chunks in row-major order, copying only each
chunk's `dirtyBounds` rect, and leaves the grid alone;
`apply` MERGES: it writes every rect cell of every delta (the written chunks therefore end up resident
and dirty) and leaves every other cell's content and dirty state untouched (`clearAllDirty` is the
reset path), so `capture(apply(g)) == snapshot` holds only for a clean `g` and a duplicate-free
snapshot.

## Integration

- Depends on: `engine.core` + `engine.math` (public). Nothing from `engine.app`,
  `engine.image`, `engine.mesh`, `engine.shader`, or `engine.rhi`. `engine.math` still propagates
  as a PUBLIC dep through `INTERNAL_PUBLIC_DEPS` although only the `.cpp` files import it — the
  project-setup tool has no narrower mode.
- Consumed by: `game` (`app.game`: colony driver, render submissions, chunk colliders)
  and `engine.tests.sim` (`sim` suite). Production sim never imports physics: the
  `sim/physics` test group (`Sim.Physics.Tests.cpp`) drives `physics::Scene` pairs against
  sim state, and both `app.game` and `engine.tests.sim` link PRIVATE `engine.physics`
  for their driver-owned scenes.
- Build: `Sim.cppm`, `chunk_grid/Sim.ChunkGrid.cppm`, `ecs/Sim.Ecs.cppm`, `footprint/Sim.Footprint.cppm`, `tick/Sim.Tick.cppm`,
  `snapshot/Sim.Snapshot.cppm`, `worldgen/Sim.WorldGen.cppm`, `particles/Sim.Particles.cppm` in `FILE_SET CXX_MODULES`; their registered implementation `.cpp` files as PRIVATE
  sources (`:footprint` and execution-only `:worldgen` have no `.cpp`);
  `setup_ppr_project(engine.sim INTERNAL_PUBLIC_DEPS engine.core engine.math)`.

## Key Files

- `Sim.cppm` — umbrella re-export only.
- `chunk_grid/Sim.ChunkGrid.cppm` — geometry, `Cell`, `ChunkGrid` interface.
- `chunk_grid/Sim.ChunkGrid.cpp` — lazy residency, dirty/activity bookkeeping.
- `ecs/Sim.Ecs.cppm` — `Entity`, `ComponentMask`, `Registry`, `View`, `EcsSection`/`EcsColumnData` interface.
- `ecs/Sim.Ecs.cpp` — slot lifecycle, column bookkeeping, `sim.ecs` error category.
- `footprint/Sim.Footprint.cppm` — pointer-free BodyState and BodyDefinition vocabulary.
- `tick/Sim.Tick.cppm` — `FixedTimestep`, `TickReport`, `StepRegistry` interface.
- `tick/Sim.Tick.cpp` — accumulator/policy math, fail-closed declaration + stable Kahn order.
- `particles/Sim.Particles.cppm/.cpp` — persistent matter records, seed/restore and local edit preparation/commit.
- `snapshot/Sim.Snapshot.cppm` — `sim::errc`, snapshot vocabulary (`BodyRecord`, `BodiesSection`), capture/apply/save/load plus exported `restore()`.
- `snapshot/Sim.Snapshot.cpp` — error category, shared `validate()`, LE codec.
- `worldgen/Sim.WorldGen.cppm` — execution/progress vocabulary.
- `worldgen/Sim.WorldGen.Definition.cppm/.cpp` — canonical recursive definition,
  `validateDefinition`, `compileDefinition`, bindings and fragment identity;
  re-exported by `:worldgen` (and thus the sim umbrella).
- `CMakeLists.txt` — `engine.sim` target registration (see Integration).

## Generation execution and noise

World generation accepts an explicit chunk scheduler, cancellation context and atomic current-stage/chunk progress. Independent chunks use bounded batches of admitted tasks, and all admitted tasks drain before generation returns or rethrows. Serial execution remains explicit and deterministic. Production uses compiled numeric recipes.

The `:worldgen.noise` partition exports numeric `NoiseFieldDesc` and a move-only compiled `NoiseField`. FastNoiseLite v1.1.1 is privately pinned behind `Sim.WorldGen.Noise.cpp`; sampling is immutable and allocation-free. OpenSimplex2, Perlin, squared-Euclidean cellular distance, cellular site values, fBm, ridged noise and progressive domain warp are supported. Compilation validates finite settings, octave/work limits and signed lattice-coordinate bounds. Compiled numeric content recipes use this adapter.

## Frozen capture and chunk rollback

`captureFull(grid[, registry], seed, context)` is the additive full-residency
capture boundary for an exclusively frozen world. It copies all resident chunks
row-major, keeps dirt unchanged and preserves the existing v4 ECS/body format;
ordinary `capture` remains a dirty-rectangle delta. Cancellation yields no partial
snapshot. Game checkpoint identity stays outside sim.

`ChunkGrid::captureChunk` and allocation-free `exchangeChunk` provide an owned per-chunk rollback/candidate seam, including residency and exact dirty/activity metadata. The caller excludes observation during exchange; ordinary writes remain monotonic in residency.

## Production generation and legacy fixtures

Production generation accepts owned validated numeric plans. The former seed-only
hard-coded generator and its archetype/pinned-hash tests now live in the game's
explicit legacy fixture, outside engine.sim and engine.tests.sim. This preserves
smoke/many-agent fixture coverage without an implicit normal generation fallback.

## Terrain filtering and certification

The numeric worldgen plan owns the shared surface/bedrock/depth helpers and
surface-relative start resolution. Raster uses global tile pore seeds and the
sum of pore/material/finishing/erosion halos. Weighted geological competition and
weak solid-only finishing precede the optional final unweighted eight-neighbor
erosion, which includes vacuum at fixed 50% adoption. Semantic keys resolve ties;
all sequential passes share the 58-cell halo bound (participant-wide maxima,
matching authored maxima6/24/4/24; numeric per-stage caps stay10/25/10/25).
Geometry routes selected cave anchors around protected obstacles. Final terrain
finishing discovers at most 4096 supported formation records against the frozen
grid, applies them in stable order, and certifies selected backbone connectivity
and actor clearance. Sky, continuous bedrock, reservations and connection cores
remain protected through all filters.

## Bounded biome samples

Explicit biome-sample layout/geometry factories select one biome and omit global
start/features/connections while reusing blob and worm generation. A shared
formation evaluator accepts a fixed local candidate domain with checked resident
support; the production wrapper retains its whole-world order/cap and backbone
certification. Game-owned preview code rasterizes bounded support chunks and
never treats a sparse sample as a complete validated generated world.
