# lib/engine/matter/

## Responsibility

`engine.matter` owns the direct pinned PB-MPM GPU solver and its resources. It
links core/math/shader/RHI, with no sim, physics, app or renderer dependency.
The game injects device/queue/shader lifetime and owns world/material/unit,
terrain, Box2D, edit and checkpoint adapters. Drawing never advances this solver.

## Public seams

- `Matter.Gpu.Types.cppm` (`:gpu.types`): source material enum, source-derived default
  profile and explicit scalar CPU/GPU protocol. The semantic record `GpuParticle`
   is 96 bytes (CPU rows, snapshots, v9 checkpoints); the device stores each
   particle as a 72-byte `ParticleWrite` hot row plus a 28-byte `ParticleReadonly`
  cold row (six FP32 fields + one u32 property index), packed and unpacked by field name.
   The device row pair is 72 + 28 = 100 bytes, not the 96-byte semantic row. Static collider stride32,
  parameter constant buffer64. F/D are four explicitly named source column
  components; no engine matrix storage inference.
- B1 `GpuMaterialProperties` is a 76-byte scalar row (alignment 4): stable substance
   ID, family and seventeen FP32 coefficients. `GpuMaterialTableView` borrows rows and
  per-particle indices during preparation only. `ParticleReadonly::m_property_row`
   is at offset 24; semantic C/phi are at offsets 88/92, hot C/phi at 64/68.
   Cohesive and compacting are adapter-only log-strain calibration laws with
   strict admission; see `docs/pbmpm-material-laws-proposal.md`. `sandYieldRatio` is legacy
  calibration, not a modulus ratio; reference density is inventory in rho/1000,
  not a multiplier in the normalized liquid equation.
- `Matter.Gpu.cpp::validateMaterialTable` enforces unique nonzero IDs and strict
  A2 domains; the game validates catalog membership. Replacement owns a copied
  table and `g_properties` buffer through cancel/publication and tick fences.
  Append may extend the table but cannot reorder or change its resident prefix.
  Every fused root binds `g_properties`; `fork_core.slang::particleProperties`
  resolves the cold index for constraint and integration. The profile owns grid,
  time, gravity, fixed-point encoding and schedule; per-substance rows own law
   coefficients. Index UINT_MAX explicitly selects profile-only engine fixtures.
- `PBMPM_ENGINE_PARTICLE_ROWS` selects the 28-byte cold ABI in both sparse
  maintenance and the fused solver independently of `PBMPM_ENGINE_ADAPTERS`.
  The no-adapter conformance shader retains its 24-byte cold ABI and global
  coefficients. Before any constitutive table read, the fused solver rejects
  absent/out-of-range storage (flag 512, field 0) or an empty/mismatched row
  (flag 512, field 1); the error node carries the property index and the particle
  field carries its owning particle row. UINT_MAX bypasses the table entirely.
- `game/colony/MatterRuntime.cpp` owns the catalog family map, density conversion,
  table identity and stable-ID lookup. Water/brine/oil/crude oil/magma are liquid;
  sand/sandstone/basalt/coal and ores are sand, with separate legacy-valued rows.
   Clay/wet sand use cohesive cap/shear; snow uses porous ellipse/dense cone.
   Pebbles/gravel stay granular with their own friction/yield coefficients.
  Other elements retain the former liquid-phase-versus-sand fallback. Only active
  particles drive sparse discovery/dispatch, never unused catalog definitions.
- Checkpoint v9 saves table policy 2, canonical row identity and complete rows;
   stable catalog IDs reconstruct device indices. v6/v7 synthesize legacy-valued
   defaults; v8 verifies policy1 and extends its rows. All preserve old numerical
   words/families and inventory, adding C=0, phi=.3; v6 keeps K2 and v7/v8 saved K.
   Unknown policy or identity mismatch
  returns `protocol_not_supported`; malformed rows/IDs return `invalid_argument`.
- The contour/body extension has a 32-byte environment constant buffer and
   64-byte immutable predicted end-pose body rows. The solver uploads the
   808-byte canonical `engine.math` contour words once. `Matter.Gpu.Compact.cpp`
   checks install precision and packs eight CPU case masks per u32 and one bit
   per 8×8 boundary tile. `GpuSolver::patchTerrain` copies changed word ranges
   into the current buffers on the solve queue and restores shader-resource state.
- `Matter.Gpu.cppm` / `.cpp` (`:gpu`): sole move-only `GpuSolver` owner. Devices with
  `WaveOps` select `fused0Wave`/`fused1Wave`; other devices retain `fused0`/`fused1`.
  These entries compile through injected `IShaderService` from one generic body
  with compile-time first-stage and cooperation selectors; the final-stage
  decision and K are runtime values in the parameter row. `:gpu.sparse` owns maintenance
  pipelines, sparse maps, two payload pools, one budget pool and first-error resources. Every
  particle binding is the `g_hot`/`g_cold` row pair; the solver never sees the
   96-byte semantic record on the device.
- `prepareReplacement` freezes step admission and allocates every replacement
  particle/shape/readback/root resource before external transaction settlement.
  `publishReplacement` moves prepared ownership without allocation/GPU calls;
  cancellation retains committed state. Fresh roots prevent stale bound buffers
  from extending old allocation lifetimes. Accounting includes staged capacity.
- `prepareAppend` shares replacement admission/allocation but GPU-copies the
  current prefix and uploads only its new suffix. `pollReplacement` proves the
  submitted copy before the no-fail publication; `cancelPreparedReplacement`
  drains before releasing either source reader or candidate. Terrain-only edits
  upload no numerical rows. Numerical CPU-upload and GPU-copy bytes are separate
  accounting fields. The host uses this transaction for inventory edits.
  Inventory-only replacements explicitly preserve the committed terrain buffers
  and environment constants, avoiding terrain reconstruction and upload.
- Replacement sparse storage privately borrows the current solver generation
  only while copying its seven owning program/pipeline `ComPtr` pairs. The
  same-device complete donor is mandatory after initialization. Only `initialize`
  builds the first empty inventory directly at epoch zero. Published empty
  generations are warm. In-place append can reuse admitted sparse storage;
  otherwise candidates allocate fresh sparse buffers. Roots stay dispatch-local. Standalone
  `SparseGridStorage::initialize` remains cold. No cache/family or extra lifetime
  owner is introduced; cancel/drain/unknown-fate rules are unchanged. One sparse
  preparation record reports cold-created/reused pairs and source epoch/rows;
  CPU preparation including allocations is measured only when the existing
  observation clock was injected (bootstrap is count-only). These are not GPU
  timings or an end-to-end latency claim. The existing resident-append leaf
  covers empty/nonempty replacement, cancellation, old readers and execution
  after donor retirement; private malformed/foreign-device donor injection
  remains source-reviewed rather than exercised through a new test seam.
- `submitResidentTick` copies committed to working and runs compact GPU discovery,
  count/allocate/insert and destination initialization plus one indirect fused
  dispatch per admitted stage; the admitted counts are K∈{2,5,10} and production
   uses eight evolving dt1/480 substeps at the world's saved K. New worlds use
   `kDefaultIterations` (K5) by reference-baseline decision; migrated v6 checkpoints
   retain K2, and v7 retains its saved K. `kSourceIterations` stays K2 for pinned
   source-conformance fixtures. `isSupportedIterations` is the shared
  admission predicate for solver submissions and game checkpoint/runtime state.
  Stage0 bootstraps scatter without a
  particle gather; stages 1..K-2 gather, constrain and scatter; stage K-1 also
  integrates, so gravity, the game brush and the sand pressure impulse run exactly
  once per substep. The stage index and K travel in the runtime parameter row, so
  only two programs exist and the shader selects the final stage by comparing
  them. Each fused dispatch owns immutable stage/K, destination-side,
  source-generation and body-base constants through fence completion; its root
  belongs to the program that stage uses. Fused0 omits unused numerical node preparation
  when a uniform finite-arithmetic certificate covers zero or one bounded box.
  Its coverage-only check uses a boundary-existence bit published with validated terrain;
  other collider/constants cases retain the original converged contact/error path.
  Fused1 retains full node preparation. The two sparse payload/index sides
  alternate per stage, and the host tracks the side and write generation the
  schedule finished on rather than deriving them from stage parity: discovery
  republishes only the first stage's destination page set, so the side the
  preceding substep wrote stays readable at its own generation. Destination pages
  and their one shared budget are initialized explicitly. Sparse capacity joins the
  prepared replacement transaction independently of spare Hot/Cold capacity.
  `pollTick` collects only the six-word error status.
- The caller validates dependent state before `publishTick`; discard preserves
  the committed epoch and rows. Fence/map/unmap errors remain copied on retry.
  Body inputs preserve collision geometry and wall velocity without reciprocal
  reaction reduction, buffers, CPU decoding or Box2D feedback.
- `beginSnapshot` / `pollSnapshot` own a full copy of one exact committed device
  epoch. Mutation stays frozen until take or drained cancellation. No automatic
  CPU mirror, candidate span or nonresident execution remains. Numerical fixtures
  publish validated results then inspect these explicit committed snapshots.
- `committedView` copies two strong row-buffer owners (hot and cold), the shared
  atomic epoch token, epoch and count in O(1). Publication revokes older
  unencoded values; shutdown revokes every value before draining. Callers expose
  the selected view only after their dependent CPU joint commit and use the same
  queue so encoded reads precede future buffer reuse. No renderer types enter
  matter.
- `drain` and `shutdown` are explicit lifetime boundaries; failed completion
  waits retain resources and dependencies must remain alive.

## Shaders and safeguards

Assets are `assets/shaders/pbmpm/{solver,fork_core,types}.slang`; source attribution,
accepted adaptations and the exact stage mapping are in its README/license.
All four source material branches, F/SVD/plasticity, static rotated boxes and
circles, tiny-mass threshold, post-contact re-encoding, volume feedback and
source integration/guardian safeguards are ported. Game radial forces use a
separate 16-byte scalar constant bound only to the final stage's immutable root.
The signed acceleration has squared radial falloff and enters displacement through
dt²; zero acceleration skips the added arithmetic. Browser control ownership
is not imported into the solver.

Terrain replacement derives one boundary-presence bit per 8-by-8 dual-cell tile,
with 32 tiles per u32, alongside its validated packed masks. The table follows the same prepared,
published and cancelled resource ownership and peak accounting as those masks;
absent terrain uses the existing dummy binding. A 4097-by-4097 domain stores
8,392,708 mask bytes and 32,900 boundary-table bytes. These are allocation sizes,
not measured traffic or timing gains. Serial contour searches skip paired ring spans only
when both tiles lack segments, preserving nonempty-cell order, nearest ties and
the existing search termination and contact arithmetic.

Grid terrain queries converge every fused-group lane before wave cooperation.
Active lanes traverse one query's ring in parallel, select squared distance then
the original cell ordinal, and retain the prior ring's result on an equal
distance. Per-cell segment arithmetic and complete-ring termination are unchanged.
Endpoint queries retain the serial search. This adds no dispatch or device buffer;
the serial entries remain the capability fallback on devices without `WaveOps`.

Terrain grid queries use sample centres (`node+0.5`), matching the quadratic
weights/APIC offsets. `terrain_motion.slang` retains canonical segments for
same-substep particle recovery and swept transport, with separate carried motion
and unchanged constitutive updates. Its clipped supercover DDA and local directed
vertex cones allow sliding without endpoint tunnelling. Recovery is not launch
velocity. Already-certified representable contact points are preserved exactly;
only uncertified boundary rounding takes the bounded outward steps.
Rounding/position certification and a 32-contact work budget fail the
working transaction with flag 256; no new device resources or CPU/GPU ABI are
introduced. The shader README documents resolution reasons and body ordering.

Checked finite integer conversion and per-node/per-field uint CAS absolute-sum
budgets prevent signed scatter overflow; every cycle resets all four budgets.
Production reserves each rounded contribution in a shared absolute budget before
signed shared addition, then reserves each nonempty local total once in the same
cross-group sparse budget before its global signed merge. Signed cancellation
does not cancel absolute budget. Shared magnitude and contributor arrays add2048
bytes (4096 total per64-thread group); device resource accounting is unchanged.
Failure rejects the working candidate, with node/field/particle evidence. Tiny
encoded mass follows the selected fork threshold. No repair clamp is
added. Two sparse payload pools plus the four-field budget have explicit accounting. Byte accounting is
explicit. Ordinary completion collects only 24 status bytes. Demand snapshots separately
account full row readback; no measured speedup is claimed.

The four nonaccumulating shared-source node stores implement finite WGSL
f32-to-i32 conversion endpoints (-2147483648,2147483520), retaining nonfinite
rejection with actual node/field attribution. The planning-owner exception is
documented in the current recovery evidence and pins WGSL2026-10-21§15.7.6.
Scatter conversions and signed absolute-sum budgets still reject out-of-range
contributions; the node-only INT_MIN result never enters signed-negation budget
accounting. The temporary26-word stage probe is removed: ordinary completion is
again six words/24 bytes, with canonical reserved dispatch words restored.


Bucket addressing converts each already-validated nonnegative position to its
integer cell before unsigned division by6. This preserves the mathematical
partition required by `floor(position)-1` and its3-by-3 stencil; a floating
reciprocal near a six-cell boundary can select the next bucket prematurely.
Both production stencil traversals check their signed2D local coordinates
before flattening or shared access and reject a malformed candidate through the
existing structural-error sink. No valid contribution is clamped or omitted.
The pinned WGSL uses floating bucket division and assumes this support invariant;
this is a native discrete-address correction, not a PB-MPM equation change.
The failure probe proved local word index-16; exact failing substep position and
compiler lowering were not captured, so those remain unobserved.

## Tests and migration status

Phase1 sparse foundation is `:gpu.sparse` / `Matter.Gpu.Sparse.cppm/.cpp` with
`sparse_grid.slang` and shared `sparse_address.slang`. It owns checked-admission
lookup metadata, compact lists/groups/rows, two page payloads and one shared
budget pool; it only encodes into the caller's existing encoder and never submits.
Every dispatch has a fresh retained immutable root. Separate publication/consume
passes and UAV barriers require no GPU spin. A current-list slot is identical
for both destinations and their budget. `settleEncoding` requires caller fence
proof or definite unsubmitted abandonment; unknown recording prevents reuse.
The argument buffer is bound as a UAV only to its finalizer writer. Existing RHI
state tracking transitions clears, shader writes and indirect reads at their
actual uses; manual argument-state round trips are omitted. Global ordering
barriers remain between maintenance/fused dispatches.
The coordinator-released Phase2 production switch passed independent review,
touched-file format/style, the Dev build and 22 focused GPU/oracle leaves on
2026-10-23; the full integration and product acceptance gates remain open.
Evidence is in `out/diagnostics/pbmpm-recovery-20261022/port/sparse-phase2-20261023/`.
Dense production payloads/budgets and world-sized
bucket scans are removed; the independent dense fork oracle remains test-only.
Production pairs recording with definite unsubmitted settlement after abandoning
its encoder, or executed settlement after the matching fence. Ambiguous submission
or completion retains the open recording and owners. Mandatory GPU groups label
tick/substep/discovery/initialization/fused/status and particle draw work. Optional
timing now reserves 44 endpoints for eight substeps and reports eight stages;
these are GPU/API elapsed diagnostics, not CPU execution-cost measurements.

`engine.tests.app` registers the `app/matter_gpu` leaves across four device
entries (`matter_terrain_gpu`, `matter_contact_gpu`, `matter_material_gpu`,
`matter_grid_gpu`) with explicit D3D12/core and GPU validation, runtime
compilation/reflection/pipeline/readback, transfer overflow, collection retry,
split-row pack/unpack, replacement accounting and the D4 dual-owner peak-footprint
probe. Cases keep a private shader/device/queue lifetime: on this host a
group-shared Slang session measured every later case's program creation 10x
slower (2.09 s -> 21.3-22.1 s per solver), so only the entry split reduces the
aggregate cost. It needs no window/demo.
`source_checks.slang` exercises actual port helpers, not a second solver.

The retired CPU `.Numerics`/`.Reference` partitions and sim `Matter.Tests.cpp`
are gone from the tree; the original source and halted CPU fidelity edits remain
archived in the task's `.slim` evidence only. They are not a fallback backend.

Current numerical, resident-status, publication-validator and append fixtures
use the same resident execution path. The completion coverage/retirement ledger
is in `out/diagnostics/gpu-authoritative-20261020/completion-20261021/`;
current integrated execution remains a separate validation gate.

The default liquid relaxation is1, inherited from the K2 stability tuning; it
still needs re-derivation for the new-world K5 schedule. The
selected fork defaults to1.5 and the historical EA pin to2, which has an
amplifying isolated density/affine-pressure mode; shader arithmetic and
fixed-point overflow checks are unchanged. Regression coverage asserts
density-error decay and bounded full-frontier motion after a5×7 dig.
