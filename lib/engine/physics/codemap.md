# lib/engine/physics/

## Responsibility

`engine.physics` is the renderer-independent Box2D integration boundary. It owns
three partitions (re-exported by the `Physics.cppm` umbrella, which holds no API
of its own): `:scene` owns the disposable world, the entity-keyed body/sensor
runtime, and the opaque serial-keyed static-body chain API that terrain
colliders build on; `:chunk_colliders` turns packed dual cases into Box2D
chains with synchronous, interest-scoped block refreshes;
`:coupling` publishes sorted sensor and contact events, body states, and
observed awake transitions through caller-owned buffers, and reserves two
explicitly unsupported force/velocity seams. `engine.physics` and `engine.sim`
are siblings and neither imports the other; the sim-side pointer-free
`BodyState`/`BodyDefinition` vocabulary (`Sim.Footprint.cppm`) mirrors the
physics structs only in part: `BodyState` alone is field-identical
(`Physics.Scene.cppm:53-62` vs `Sim.Footprint.cppm:19-26`), while
`physics::BodyDefinition` (`Physics.Scene.cppm:30-51`) carries six extra
pose/velocity fields — `m_x`, `m_y`, `m_angle`, `m_velocity_x`,
`m_velocity_y`, `m_angular_velocity` — that `sim::BodyDefinition`
(`Sim.Footprint.cppm:28-43`) lacks. The game driver merges the two sides
via `mirrorDefinition` (`game/colony/ColonyDriver.cpp:40-66`) without a
dependency between the modules.

## Seams

`Scene::validateParticleImpulses` exposes the same const whole-batch preflight
used by apply, allowing a game owner to validate before acknowledging GPU
publication. The caller must retain exclusive pending-tick ownership through
preflight, GPU acknowledgment, impulse apply and Scene step; validation alone
does not grant a mutation lease.

`Scene::commitParticleCoupling` advances that same validated pending frontier
without applying an impulse or waking a body. The game's resident route checks
the captured body states independently before GPU publication, commits this
one-way frontier, then steps once. Bidirectional apply retains its existing
whole-batch checks and delegates only its bookkeeping tail to this commit.

- `:scene` (`Physics.Scene.cppm` / `Physics.Scene.cpp`) — opaque, RAII-owned
  world with fixed-step configuration, body and sensor creation, sensor/contact
  event draining, sleep controls, and generation-safe handles.
  - `Scene::Desc` defaults to gravity `(0, -9.8)`, `m_fixed_dt` 1/60,
    `m_substeps` 4, `m_enable_sleep` true. `initialize` fail-closes on
    non-finite gravity/timestep, zero/overflowing substeps, or double init;
    `shutdown`/`dispose` are idempotent and also run from the destructor.
    `clear()` destroys every entity body while the chunk chains and the shared
    chain body survive, because `ChunkColliders` owns the chain lifecycle.
  - `BodyHandle` pairs `m_entity` with a per-`Scene`-lifetime `m_serial`
    issued from `m_next_serial` starting at 1 (zero is never issued); every
    lookup requires both to match, so a stale handle to a recycled entity
    fails with `invalid_argument`. `createBodies` takes parallel entity /
    definition / handle spans, validates the whole batch up front (nonzero
    unique entities, finite pose/velocity, positive density, non-negative
    friction/restitution, nonzero category bits), and rolls back every body it
    created when any step fails. Bodies opt in to contact, hit, and sensor
    events at creation (Box2D requires the non-sensor visitor to opt in
    too); `attachSensor` adds an `isSensor` shape carrying a caller `m_kind`,
    and a disabled definition is a validated no-op.
  - Static terrain enters through the serial-keyed chain API:
    `createChunkChain` / `replaceChunkChain` / `destroyChunkChain` over
    `ChainDefinition` (ordered world-space points, explicit exterior ghost
    points for open chains, single material slot, `m_loop` flag). Open chains
    need at least 2 points, loops at least 4; every segment must clear a
    0.01-unit kissing threshold. `replaceChunkChain` creates before destroying
    and asserts the destroy side cannot fail. All chains hang off one shared
    static `m_chain_body`, so entity zero in contact events identifies the
    Scene-owned chunk-chain body.
  - `step()` advances the world by the configured fixed dt, clears and refills
    the sensor-event buffer (dropping pairs whose owner or visitor is unknown),
    and arms the one-shot contact latch. `drainSensorEvents` fail-closes with
    `no_buffer_space` without consuming when the destination is short.
    `drainContactEvents` drains the last step exactly once
    (`m_contacts_drained`): an empty destination skips the drain and leaves
    contacts available, and a short destination fails without consuming so the
    caller can retry with a bigger buffer. Contacts normalize to ascending
    entity pair (swapping the normal with the entities) and sort by pair, then
    end/begin/hit kind, then contact point, normal, and approach speed.
  - Sleep control is `enableSleep` / `setAwake` / `isAwake`; `state()` returns
    the pose plus linear/angular velocity snapshot.
  - Particle coupling uses plain numeric `BodyBoundarySnapshot` records and
    `ParticleImpulse` batches. `beginParticleCoupling` excludes stepping and
    chain updates until apply/cancel. Apply validates the complete
    sorted identity/serial/source-pose/finite batch before Box2D impulse calls,
    waking only bodies receiving a nonzero impulse. A successfully published
    tick advances a monotonic frontier bound to one world; failed/cancelled
    admission permits retry, while clear/reconstruction resets that binding.
    The Scene owns physical impulse application; no GPU or matter import exists.
    The ledger records submitted impulses. Static/kinematic/fixed-rotation bodies
    and Box2D's existing velocity guard need not realize that full momentum gain;
    this adapter adds no cap and does not overwrite resulting velocities.
- `:chunk_colliders` (`Physics.ChunkColliders.cppm` / `Physics.ChunkColliders.cpp`)
  — `install` validates finite world geometry and the minimum cell size for
  Box2D's 0.01 m chain segments. `refreshBlocks` takes the current packed dual
  case words (including the protected rim), changed dual coordinates, and
  interested native chunks. It deduplicates the intersecting 16×16 dual blocks,
  builds entering blocks, refreshes dirty blocks and affected ghost neighbours,
  and retires exiting chains before the next step.
  - The colony keeps its padded body neighbourhood and adds
    `appendSweptInterest` from each live body before stepping. `Scene` predicts
    next-step free motion from the current centre of mass, linear velocity,
    fixed timestep and gravity scale. A rotation-safe radius expands that
    sweep before it is intersected with native chunks.
  - Extraction uses the directed `engine.math` chords, with solid on the left
    and disconnected saddles. A sorted endpoint walk joins signed 1/32-cell
    keys, then converts the points to metres. Open chains read their exterior
    chords from the packed cases even when the neighbour is not materialised.
  - The ordered payload diff retains unchanged handles by comparing points,
    loop flag, and both ghosts. A block creates its replacement chains before
    retiring old ones. Scene's short update token excludes stepping during
    refresh; a failure after mutation starts prevents publication and stepping
    by the caller. `chainCount`, `blockChain`, and `blockChainHandle` inspect
    materialised blocks.
- `:coupling` (`Physics.Coupling.cppm` / `Physics.Coupling.cpp`) —
  "coupling" here means the per-tick publish of physics state into
  caller-owned simulation buffers; it owns no bodies, no chains, and no
  memory beyond one previous-awake snapshot (`m_previous`).
  - `publishUpdates` takes caller-supplied sorted entity handles plus
    caller-owned `states` / `sensors` / `wakes` / `contacts` spans and counts.
    Handles must be strictly ascending by nonzero entity (else
    `invalid_argument`); `handles` and `states` must match in size and `wakes`
    must hold at least `handles` entries (else `no_buffer_space`). It reads
    each body state and awake flag, diffs awake against `m_previous` to emit
    `WakeRecord` transitions, drains and canonically sorts sensor events (by
    sensor entity, visitor entity, kind, then begin/end), and drains contacts
    only when the contact destination is nonempty. Nothing is committed until
    every read and drain succeeds, so a failure leaves `m_previous` and all
    counts untouched. The canonical body/wake order and the drain-once contact
    semantics are what make twin-driver determinism comparisons meaningful.
  - Two reserved seams are declared but not wired: `applyBoundedForce`
    (bounded particle forces and torque) and `sampleBoundaryVelocity`
    (boundary velocity sampling) both return `function_not_supported`.
  - Only `engine.tests.sim` exercises `Coupling` today (the
    `ladder_door_vent_sensor_begin_end_are_published` test); the game driver
    mirrors body states itself and does not use this partition.

## Dependencies

`engine.core` and `engine.math` are public target dependencies
(`INTERNAL_PUBLIC_DEPS` in `CMakeLists.txt`); vcpkg `box2d` 3.2.0
(`box2d::box2d`) is private (`EXTERNAL_SYSTEM_PRIVATE_DEPS`). The boundary
holds by construction: Box2D headers (`box2d/box2d.h`) and every `b2*` id
(`b2WorldId`, `b2BodyId`, `b2ShapeId`, `b2ChainId`) appear only in
`Physics.Scene.cpp`, behind the file-local `Scene::Runtime`. No exported
partition mentions Box2D — `:scene` exposes only engine-core scalars, `std`
spans, `std::expected`, and `std::error_code`; `:chunk_colliders` imports `:scene`, `engine.core`, and `std`, while `:coupling` imports `:scene` + `std` only (`Physics.Coupling.cppm:5-6`). Box2D types must
never leak past this module boundary.

Consumers link PRIVATE, mirroring each other: `engine.tests.sim` links
`engine.physics` PRIVATE for its `sim/physics` test group
(`lib/engine/tests/sim/CMakeLists.txt`, `Sim.Physics.Tests.cpp`), and the game
demo links it PRIVATE under the Slice 4 grant (`game/CMakeLists.txt`:
"driver-owned physics Scene + chunk colliders ... box2d stays behind
engine.physics"). The game owner is `game/colony/ColonyDriver`, which holds a
driver-local `physics::Scene m_scene` plus `physics::ChunkColliders
m_colliders` (`ColonyDriver.cppm`), initializes the world with sleep disabled
and the fixed 1/60-tick 4-substep desc, and never touches `Coupling`.
World-unit convention is identity, not a conversion: one physics world unit
covers one cell (`ColonyDriver.cpp`, `wakeBodiesNearEdit`), so the driver's
`mirrorDefinition` copies `sim::BodyState` pose/velocity verbatim into
`physics::BodyDefinition`, agent chunks derive from body positions by plain
truncation (`static_cast<u32>(pose->m_x) / sim::kChunkEdge` in
`agentNeighbourhood`), collider views carry `sim::kChunkEdge` as the edge with
`sim::ChunkPos` cast field-for-field to `physics::ColliderChunkPos`, and
per-tick collider budgets are `kColliderBudget` 2 (`kSpawnColliderBudget` 64
at spawn). (The eye z = -0.5 seen in `game/main.cpp` is a camera placement,
not a physics conversion — physics is 2-D and has no z.) The driver prepares
views over the agent-neighbourhood seed plus one 3x3 ring-closure per entry
and caches and delta-reuses the element copies across ticks. Sealed edits
supply their touched chunks directly to the collider rebuild; it calls
`Scene::clear()` (bodies go, chains stay) on shutdown before disposing the
scene.

Chunk collider edit cohorts retain old chains while bounded replacements are prepared. Scene update tokens exclude stepping until commit/cancel; an active cohort borrows a Scene that must outlive the collider manager. Destroy/cancel the cohort before resetting that Scene.
