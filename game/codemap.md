# game/

## Responsibility

Read the [game design constraints](../docs/game-design-constraints.md) before
proposing changes to rendering, simulation, or shared world state.

`app.game` is the reference client for PPR: an interactive generated colony plus headless smoke checks. `demo::GameApplication : ApplicationEditor` wires the session owners to framework callbacks and coordinates startup, frame submission and shutdown. The editor base owns window, player, camera, viewport, UI service and both render passes.

## Entry and configuration

- `main.cpp`: thin entry point calling `runGame` exported by `game.application`.
- `Game.Application.cppm/.cpp` (`game.application`): resolves invocation through `Game.Config.*`, loads the display overlay through `display/Game.Display.*`, applies explicitly supplied startup validation settings before GPU work, and dispatches the selected command. Help is generated from schema declarations; invalid usage exits 2. Smoke returns its error value. Interactive `app.run()` errors are printed and returned; unexpected exceptions escaping that boundary invoke `hal::fatalExit`.
- `Game.Config.cppm/.cpp` (`game.config`): typed game command/profile/exit schema, combined CLI and configuration resolution. Distinct command selectors conflict; they are not gameplay toggles. Use `--help` and declarations for the current option set.
- `display/Game.Display.cppm/.cpp` (`game.display`): draft validation/provenance, persistable overlay merge/encode/atomic write, overlay load, and injected-time Keep/Revert state. Overlay precedence is base < overlay < environment < CLI. The panel produces intents; application-level generation/ack checks govern native/surface changes. See [DisplayControls](../lib/engine/app/DisplayControls.md).
- `automation/Game.DisplayExercise.cppm/.cpp` (`game.display_exercise`): permanent real-window display exercise. The injected-time driver emits typed panel/window intents (Apply/Keep/Revert/timeout/Reset/Save, live picture edits, minimize/restore, quit), waits for matching acknowledgements and fresh presented frames, requires exact framebuffer-derived R/S/B plus the accepted reconstruction-history reset stamp for P cases, records trial armed/kept and tested fullscreen modes, enforces the transition/load/run deadlines, and writes incremental atomic schema-1 JSON, logs and captures from a fresh isolated output directory. The host dispatches through the same intent handler as the panel and resolves an isolated overlay in the exercise output directory. See [DisplayControls](../lib/engine/app/DisplayControls.md#automated-display-exercise).
- `diagnostics/Game.ProfileCapture.cppm/.cpp` (`game.profile_capture`): bounded profiling capture
  state machine for `--profile-capture=systems|graphics --profile-output=DIR
  --profile-workload=frozen|live`. It owns readiness (120 accepted fresh scene
  frames and 2 s active presentation), the session-token `stop.request`
  rendezvous, atomic `ready.json`/`final-state.json` evidence and the vendor
  operation sequence. The application admission hook applies the production
  pause for frozen captures before the first tick. The private
  `diagnostics/Game.ProfileCapture.Nsight.cpp` adapter is the only translation unit that
  includes the optional Nsight Graphics SDK headers; no NVIDIA type crosses the
  module interface and normal gameplay never constructs an adapter. See
  [profiling](../docs/profiling.md#maintained-lighting-capture-nsight-systems-and-graphics).
- `Game.WorldgenWorkshop.cppm/.cpp` (`game.application:worldgen_workshop`): authoring session, immutable worker requests, bounded cancellation, preview/export and owned `AuthoredGameSource` preparation. Standalone Start validates the current owned snapshot through the existing WorldJob; publication commits its source for later New Game. Return restores the retained game while preserving the authoring session. See [Workspace usage](../docs/worldgen-content.md#in-game-worldgen-workshop).

## Interactive flow

1. Initialize the editor and lane-affine game matter runtime, then request a candidate session. Independent main-owner simulation service admits worker generation and publishes the CPU driver after acknowledged simulation-resource preparation; a loading presentation is telemetry, not admission permission.
2. `session/Game.SimulationController.*` owns wall time, pause, step, speed changes, the next tick deadline and completed-tick measurements. Only fresh admission spends elapsed time; pending GPU completions and held slices use zero elapsed. The session settles frame acknowledgments, finishes pending physics, delivers controls, then admits due work without requiring another frame. Presentation advances platform/input/camera/UI and captures only committed owned `SimFramePacket` state. Preparation validates tick/world-generation coherence and builds owned `GridStagedFrame`; debug instances become `TriangleStagedFrame`. The UI uses client data and result-fed render diagnostics, not live worker caches.
3. Editor render sends owned frame/pass/UI payloads to the render lane. Grid/triangle pass mutation, upload preparation, encoding and presentation run there. Inline hosts consume the same request structure without transport.
4. `game.application:session_service` owns typed control/result delivery. The base frame-credit receiver settles immediately; game acknowledgments, UI controls and native close wait for exclusive main service through GPU publication and dependent Scene commit. FIFO controls preserve repeated toggles/steps; native close is an unordered safe-point latch. World/job stamps reject stale orders. Dropped or unapplied presentation payloads remain pending for a real later frame.
5. Shutdown stops mutating-control admission, detaches/drains matter on the live lane, proves independent frame/control completion while retaining CPU header owners, closes the finite result receiver, drains detached worker owners, and finally delegates service/window teardown. Unknown completion fail-stops before dependent release.

The resident solver owns current/candidate numerical particles. Normal ticks
return compact status, check the captured body epoch, commit one-way Scene
coupling and step Box2D once; normal frames carry a shared GPU view without a
CPU particle mirror or batch upload. Metadata prepares only at world/inventory
admission. Checkpoint, preview, inspection and edit coverage request exact demand
snapshots on existing workers, with simulation admission frozen while UI/render
continues. New worlds use `matter::kDefaultIterations` (K5). Complete v7 payloads retain the world schedule; v6 migrates to K2.
Atomic file saving retains the same ownership protocol.

Preparation readiness separately matches an actual-present resident stamp for
the acknowledged world/job/generation, publication, terrain revision and joint
tick. CPU preparation, queue acceptance and GPU completion do not release it.
The initial expected publication is held stable while the modal is open.

Controls and panel intents are declared in `Game.Application.cpp` and `ui/ColonyPanel.*`: pause/step/speed/regenerate, inspect/dig/build/demolish, agent selection/follow, grid/edit overlays, help, tool-driven Colony management/tool context, independently visible Performance, Display and Menu Quit. The Display window keeps the switching transaction plus live pixelization, sky, HRC inspection and post controls. Regeneration is confirmed and deferred to an update boundary; Quit and native close share the host's dirty-draft/cancellation/drain path.

`--game-speed` and the live selector request 30/60/90 ticks per wall second
at 1×/2×/3×. The default 2× is real time. Each game tick runs controls,
ECS and Box2D once with eight fixed 1/480 s PB-MPM substeps. Rendering
follows its own deadlines. The driver preserves fractional game credit;
the session keeps at most one additional overdue wall interval.
Game time advances only by committed ticks at 1/60 s each. Pauses and world
changes discard measurement windows. A speed change preserves earned credit
at the previous rate; overload reports the actual rate without changing the
selection. `--repro-ticks` stops at the requested joint release.

`GameSession` in `session/Game.SessionService.*` owns the active and retiring
drivers, matter runtime and delivery queues. `settleAcknowledgments` takes
pending results then unconsumed retained results before callbacks can pump
new arrivals. `startRuntime` retains the startup
request; `advanceRuntime` collects it once and only checks readiness for work
owned by other coordinators. The session transfers exclusive driver
ownership to `WorldJob` for preview, checkpoint and retirement. It pauses the
driver for capture, restores its pause state on rejected admission and keeps
it unavailable while held by a job or draining for disposal. `GameSession`
resumes ordinary captures, restoring pause on checkpoint completion or preview
settlement. Workshop returns use the world transition instead. `settleDeviceWork`
collects pending startup, detaches active, retiring and job-held drivers, then
collects runtime shutdown. The host supplies the native and render wait pump
and requires proof of device quiescence before releasing presentation owners.
`WorldSession` in `world/Game.WorldSession.*` owns jobs, workshop restoration,
candidate admission and transition policy. `requestReplacement` selects the
checkpoint, authored draft or default preparation and reserves the next driver
generation. Only accepted requests change transition facts and pause the driver.
The draft becomes the reload source on publication. `advanceCandidate` settles
renderer replies before worker cleanup, protects prepared device owners and
returns the job snapshot alongside the transition step. Rollback restores the
visible identity without replacing the failed job's diagnostic. `settlePresentation`
matches the first clean live resolve to the active transition or resident world,
independently of grid consumption. `WorldUpload` retains one command
across busy retries, marks it waiting before dispatch and accepts one matching
result by kind, sequence, job, generation and fingerprint. The sequence spans
game and workshop uploads. `advanceWorkshopUpload` owns preview supersession,
staging and game picture restoration. An open Workshop with a returning
transition stays in the return path through resume and presentation. Close
can bypass the picture only after resume. The host frames each new preview and
dispatches the requested submission, game start or return to play.
`GamePresentation` retains matching grid acknowledgments during checkpoint
and diagnostic capture, then applies them when the driver returns.
`WorldJob::update` takes admission and
cleanup permissions independently. A retained begin header blocks cleanup.
`WorldJob::checkpointJob()` identifies the last admitted job through retirement;
rejected requests do not replace that classification.
Save and reopen workers own their slot path by value. The host chooses the
exercise directory or executable directory; storage locking remains with the slot.
`prepareGameDriver` in `world/WorldJob.cpp` attaches the generation-matched
presentation and initializes a playable driver for both ordinary generation
and Workshop drafts.
`GameDiagnostics` in `diagnostics/Game.Diagnostics.*` owns screenshots, profile capture
and loading and live-frame observations. It
correlates GPU stage retirements and lighting submissions in `GameTelemetry`.
Performance → Details separates return cadence from world latency. The latter
matches a committed owner/world/sequence to its first successful present
return. Enqueue, queue, preparation and presentation are host intervals;
acquisition is part of presentation. Surface fence bounds cover all timed
surface submissions, including repeats. Join `fence/drained` trace records
to `presentC/return` by frame and fence, not by delivery timestamp.
`ProfileFrames` measures active presentation between accepted scene frames
of one world. `ExerciseFrames` correlates delayed pictures with live edits.
`display/Game.DisplaySession.*` owns monitor observations, startup settings,
the overlay path and display transaction policy. The panel retains its
editable draft and confirmation state. `Game.WorkshopDocuments.*` owns
revision-bound Open/Exit requests, source-load tracking, draft edits and
preview matching. The host applies authorized exits and world changes.
`GameAutomation` in `automation/Game.WorldAcceptance.*` owns the acceptance run,
reproduction targets, display and terrain exercises and their evidence.
`automation/Game.Automation.cpp` runs offline validation and writes explicit Lighting Lab repro evidence.
`--capture-frame PATH` alone requests only the PNG. With `--repro-ticks N` in Lighting Lab,
use fresh paths for both the PNG and its `.pprbasin` sibling. The game checks the presented
release and reconstructed inventory against the same target. A failed sidecar returns an
error and preserves the successful PNG. Run `scripts/tests/test_game_capture.py` via
`python -m unittest scripts.tests.test_game_capture` with `PPR_CAPTURE_APP` set to the
staged executable and a graphics session available.
`GameTools` in `Game.Tools.*` owns input actions, gestures, panel data,
agent selection and camera follow. `ScreenMap` maps picks through the camera snapshot. `ToolFeedback` owns
the projected agent rings, brush, pin and footprint preview scratch.
`GamePresentation` owns the frame packet, particle cache and `GameActors`,
which stages bodies, paths and grid outlines. Resetting sample history
preserves actor resources and pending uploads across world replacement.

Display settings pace the client. A joint release stages one replaceable
grid/actor snapshot before the next tick. `session/Game.Presentation.*` hands it
off at most once while that tick works on separate particle buffers. The
lane checks the exact writer and source at enqueue and claim. The solver
publishes on that same lane, retiring old world offers until main releases
the joint boundary. Scene selection checks the particle epoch before GPU
use. An expired view never grants access to reused buffers.
Terrain dirt remains pending until matching consumption. The simulation
does not wait for a frame acknowledgement to advance.

Two game-owned pose samples drive marker, path, follow and pick coordinates.
GridPass owns the matching GPU position history. Camera changes can redraw
the renderer-owned released scene; retained C repeats the resolved picture.
The performance panel samples successful surface returns, including repeats.
`PPR_FRAME_TRACE=1` records `simulation/commit` with the joint tick in
`revision`, separately from `presentC/return` and the visible boundary.

When the session has a controlled actor, WASD supplies held fixed-tick commands
ahead of camera input. Opposing directions cancel. Focus loss, UI keyboard capture,
pause and new-game requests clear the command. Camera input rates reset when
gameplay retakes key ownership while preserving Inspector follow; arrows and
mouse remain camera controls. Focus centers the metre-sized actor at inspection
zoom and refreshes the viewport offset on resize. Cancellation restores the old
session with a neutral status. Asynchronous close keeps the active render bundle
while the worker disposes the CPU session, rather than applying an empty catalog.

## UI ownership

See [ui/codemap.md](ui/codemap.md). Game-owned presentation now lives under
`ui/`, with stable existing panel module names. `game.ui.model` captures only
queried cells, scalar reports and cached panel-safe agent summaries before the
synchronous draw. Names/rows are valid for that call only; actions dispatch after
it. `game.ui` owns modal/feedback drawing, while this host owns world/camera
projection, simulation, lifecycle and workshop/display transactions. World-job
progress vocabulary lives in `colony/WorldProgress.cppm` independently of the host.

The merged workspace keeps draft index/qualified asset identity in game UI and
defers selection until old controls emit owning edits. Host mutation dispatch
precedes Start and rechecks current validation. A preview-drain phase settles
shared render commands before a generation phase exclusively pumps WorldJob and
loading presentation. Its per-request callable owns the authoring snapshot;
cancel/failure preserves editing, publication commits the future game source.
Return retains driver/camera/pause, Quit uses the unsaved transition. Gameplay
chrome reserves the left rail in picking; native input capture protects the
summary overlay and background feedback cannot cover opaque windows.

## Colony modules and workloads

Matter lifecycle requests continue across main-service turns on the existing
single RenderLane operation slot. Session mutations retain their FIFO/cursor
while frame/grid acknowledgments and the independent close latch remain
collectable. Slot readiness drives notified continuation eligibility; only GPU
fences and existing worker/tool predicates use timed polling. Workshop return
retains its own resume/finalization continuation. Game settles Matter before
the base renderer teardown proof and lane stop.

See [colony/codemap.md](colony/codemap.md) for the `game.colony.*` modules. Sim numerical state remains renderer-independent; the game driver and `SimFramePacket` bridge the explicit renderer-neutral GPU view to app rendering. Physics Scene and ChunkColliders are driver-owned; Box2D stays inside `engine.physics`.

- `--smoke`: separate headless rendering-enabled Application, generated-cell offscreen readback.
- `--auto-exit` / `--exit-after S` bound graceful runs; the retired `--profile100` option is rejected.
- CSV timing, scripted profiling edits/pan, load/time-trial commands and game-local exception interception are retired. HAL profiler scopes and crash handling remain.

## Build and tests

`CMakeLists.txt` registers the colony modules including `game.colony.matter`, plus `game.config`, `game.display`, `game.display_exercise`, `game.profile_capture`, `game.application` and thin `main.cpp`. The game and tests share the partitions listed in `Game.Application.cppm`. `app.game` links core/app/math/shader/rhi/sim publicly and physics/matter privately. `session/Game.SessionService.Tests.cpp` exercises the production inbox through a real render-lane wait pump and stale tool delivery. `world/WorldJob.Tests.cpp` covers candidate cancellation, frozen capture and retirement in `world/WorldJob.*`. `colony/content/Content.Pack.Tests.cpp` checks workshop discard authorization against a changed draft revision. Every explicit executable build stages shaders, textures and meshes when present through the independent `app.game.assets` prerequisite. Asset edits, additions and missing deployment files do not require relinking; files removed from source are pruned from deployment.

The game build registers `game.tests`, the split `game.tests.worldgen_preview`
entry, the bounded `game.tests.lighting_lab` entry, three independently locked GPU lifecycle entries
(`game.tests.matter_edit_gpu`, `matter_coverage_gpu`, `matter_restore_gpu`), and
the `app.game.worldgen_frontier`/`worldgen_hollows` profile validations unless tests
are explicitly disabled. The CPU entry excludes `game/checkpoint_gpu` and the two
heavy preview replay/crop leaves; the worldgen entry uses `PROCESSORS 4`.
Each GPU entry has its own 180-second ceiling and unchanged explicit validated
D3D12/4103-grid/eight-substep/new-world-K5 fixture. `game.tests` stages its shader assets
independently. `Game.Config.Tests.cpp` covers invocation compatibility, source
precedence and help; `diagnostics/Game.ProfileCapture.Tests.cpp` covers readiness/frozen
pause/stop-token/shutdown/sdk-sequence behavior; `display/Game.Display.Tests.cpp` covers drafts, persistence and
Keep/Revert. Engine test targets never depend on these game modules.

The game-owned world coordinator retains immutable requests, job-local cancellation and isolated candidate drivers. Independent worker admission is explicit; default WorldJob callers retain the original loading-presented gate. Cancel/failure before renderer activation admission preserves the old session; activation admission latches commit intent, and post-activation attachment/presentation failure is terminal while owners remain retained through real retirement. Only detached drivers may enter worker cleanup/capture. Normal startup loads the authored pack/profile/seed and initializes one actor. Independent render controls stage/activate owned terrain separately, and the modal remains through real presentation. No frame result or loading acknowledgment is fabricated. Integrated responsiveness remains unverified: cold command finalization occupies the sole device lane for about40s. Matter now uses retained asynchronous operations; the renderer retains its existing synchronous teardown policy. No timeout, resolution, schedule or backend workaround is adopted.


`--worldgen-preview --worldgen-output=<directory>` exports material/biome/temperature/initial-matter P6 PPM overviews and a bounded JSON report through `colony/worldgen/WorldGen.Export.cpp`. It is a headless authoring path; see `docs/worldgen-content.md` for resolution, orientation and baseline semantics. Mandatory current-state checkpoint envelope v7 is owned by `game.colony.checkpoint`, with dimensioned raw sim snapshot v5. The saved iteration schedule is retained; v6 migrates explicitly to K2. Historical seeds never replace evolved columns; detached restored owners stay frozen until runtime attachment.

`--worldgen-preview --worldgen-gpu-output=<directory>` explicitly enables a rendering-capable,
UI-free frozen diagnostic host after generation. `colony/worldgen/WorldGen.Capture.cpp`
uses the real GridPass, offscreen render targets and GPU readback for metre-based
start/seam/surface/texture closeups. Blocking upload/completion is restricted to
this host; GPU quiescence is enforced before releasing resources. Explicit RHI
validation settings apply before initialization. See [authoring diagnostics](../docs/worldgen-content.md).

The opt-in `--worldgen-acceptance` command is an interactive production-path
acceptance sequence driven by `automation/Game.WorldAcceptance.*`: stationary/pan/zoom, a presented seam
edit, preview switches and two acknowledged New Games with resource retirement.
It requires authored sessions and reports incomplete shutdown as failure. See
[worldgen authoring and diagnostics](../docs/worldgen-content.md) for scope and
measurement limits. `--worldgen-report` mirrors render-owner observations through
frame results; neither option reads worker-owned pass state from main.

The world-work modal displays one stage-local progress bar: measured raster/staged chunk counts when available, otherwise an explicitly indeterminate animation driven by the injected application clock. It does not infer overall completion or number preview/cleanup states as generation steps.

## Display exercise

The game and tests both build `game.application:terrain_exercise`.
`automation/Game.TerrainExercise.*` owns the native toolbar, brush-surface and
continuous-replay probes. It records actual intent, pick and presentation
evidence. Each turn borrows the current window input services, driver,
UI and camera data. `ScreenMap::pickTerrain` is shared with production
gestures, including chrome rejection. Switching actions schedules cleanup
of held brush input before resetting the evidence.

`app.game --exercise-display --exercise-output=DIR` runs the permanent
real-window exercise on the ordinary Lighting Lab at 1024 with an isolated
picture-settings overlay inside `DIR`. The driver dispatches only production
panel/window intents and advances on real acknowledgements, observed geometry,
genuine focus/minimize events and injected deadlines; it never clicks the GUI,
mocks the window, calls a renderer setter or applies a second settings policy.
It records logical requests separately from observed framebuffer extents and
covers the nine ordered groups in [DisplayControls](../lib/engine/app/DisplayControls.md#automated-display-exercise).

`display-exercise.json` is written incrementally and atomically with ordered
case/ack/extent/revision/image/cleanup evidence; PNG captures and
`display-exercise.log` sit beside it. Exit 0=passed, 1=failed, 2=invalid
invocation, 3=incomplete-or-unsupported; an unsupported capability or an
unobserved required event is never reported as a pass. `automation/Game.DisplayExercise.Tests.cpp`
drives the injected-time state machine without a window.

## Authored Lighting Lab

The `lighting_lab` world record is one fixed 1024-square recipe owned by
`colony/worldgen/WorldGen.LightingLab.cpp`. `prepareWorld` builds its ordinary
`sim::ChunkGrid`, catalog-keyed material blocks, initial matter columns and
actor start without procedural rasterization, then constructs the normal
`PreparedWorld`. There is no lab-specific renderer branch. The spawn
`(744.5, 16.5)` and map-centred 1056-cell overview are unchanged.

| Fine-cell area | HRC station |
|---|---|
| `y=768`, `x=32/232/432/632/832` | Dark, aperture, emitter, colored L, and spectral panes |
| `y=512`, `x=32/232/432/632/832` | Open/sealed/stained doors, one-cell seal control, and concentric pillar rings |
| `y=256`, `x=32/432/800/876` | Chunk seam, thermal/PBR swatches, 48×48 Cornell room, and 88×56 translucent pile room |
| `y=32`, `x=32/152/272/392/512` | Sand, water, magma, cohesive clay, and compacting snow basins |
| `y=32`, `x=752/872` | Sealed oxygen and steam chambers |

Permanent walls use non-diggable `lab_seal`, an opaque cell material with no
particle form. The `lab_wall` coupon at `(724,40)` remains an ordinary dig and
rebuild target outside the rooms. Worldgen acceptance digs `(511,276)` and
`(512,276)` across the chunk seam in the second metal swatch.
The pillar room has an amber 5×5 lamp at
`(906,571)` and teal and violet 3×3 lamps at `(898,565)` and `(910,561)`.
Each of its two rings has eight pillars around `(904,568)`. The inner 5×5
translucent pillars use offsets `(±14,±6)` and `(±6,±14)` so filtered light
can pass between the outer 9×9 opaque pillars at axial distance 28 and diagonal
offsets `(±20,±20)`. Polluted ice and crystal each occupy opposite pairs,
with ice, clear quartz, ruby glass, and amber glass in the other positions.
The two warm filters reuse authored ruby and quartz texture sets with selective RGB
absorption. The open doorway room has an 8×48 lamp strip against its inner
left edge: six eight-row emitters from red at the top to violet at the bottom.
The stained doorway room has an 8×24 pure-white lamp and a two-cell-thick
window in the same colour order, with one absorbing glass per four-row band.
The rainbow lamp and stained-glass materials are specific to the lab and
reuse its existing texture sets.

The spectral room has separated amber, teal, and violet sources along
`y=876..877` just inside the sealed roof. Its free-standing amber and cyan panes span
`x=880..927` at `y=848..853` and `y=794..799`, respectively. The gaps above,
between, below and beside the panes are vacuum. The separate pile room places
a white lamp at `(920,298)` over three stepped rows of amber and cyan blocks.
The panes, blocks, and inner pillars use authored RGB absorption. The
non-emissive members of those stations use nonzero emission strength with RGB
`(0,0,0)` to participate in HRC without glowing. The crystal pillars also
retain their authored emission.

`game.tests.lighting_lab` covers exact cells, complete seals, both rings,
the lamp and pane palette, transmission ordering, translucent pile colors and
occupancy, deterministic seed columns, matter laws, checkpoint state, and
1024 rendered admission.

Retained picture settings are `game.world_light.sky_hour` (-1 black boundary),
`game.world_light.diagnostic` (off default; probes/source/occupancy), `game.pixel.scale`
(P1..P8, default 3) and the unchanged `game.post.*` tuple. The diagnostic
reads the published HRC field; sky, diagnostic and post changes ride the next
rendered frame without resetting world lighting or screen history. The Display
window edits them live, Save persists them, and Reset restores the factory
defaults for lighting/post (live pixelization is saved but is not part of Reset).
Legacy file overlays drop the retired transport/cascade fields and map jump or
cascade diagnostics to off. Other invalid keys and values still fail resolution,
including explicit use of retired options on the command line.

## Joint world transition

`world/Game.WorldSession.*` owns value-only transition phases used by the real host
and focused tests. Replacement snapshots/logically detaches the old driver
before candidate GPU preparation, keeps the old Runtime owner valid through
reversible preparation, and treats renderer activation admission as commit
intent. Its exact activation ACK precedes candidate attachment and the
exactly-once WorldJob/host ownership transfer. Old GPU view selection is disabled
between activation admission and joint publication; ordinary frames remain
nonblocking. Each candidate `begin` command carries the world edge with its
header so appended terrain-word uploads are dimensioned and admitted against
the same domain. Pre-activation cancellation drains both candidates before resuming
the retained identity/pause/readiness facts. Post-activation attachment or
unknown completion errors retain the established terminal/quiescence policy.

Workshop Return resumes/binds the retained driver and restores the camera while
remaining frozen. It emits the restored resident bundle with progress UI and
finishes only when the delivered actual-present stamp matches its reservation,
world/job/generation/fingerprint, publication, terrain and joint tick. Activation
alone cannot clear the modal. Close may abandon visibility after owned operations
settle, then follows normal detach/drain. Normal simulation does not wait for
presentation after this one-time transition.

Workshop entry holds an O(1) strong copy of the final jointly committed particle
view before transferring Driver to the capture job. Retained game frames select
that exact lease through `selectWorkshopRetainedParticles`; otherwise a final
publication can revoke the pass's older cached view and reject the whole frame,
including detached UI. Selection requires the retained game identity and stops
at preview activation admission, preview display, finish or another world
transition. The held copy clears at activation/new-world admission, completion
and terminal cleanup; existing renderer epoch/world checks and fence-held readers
remain authoritative. The current correction is implemented pending focused
execution and unchanged interactive verification.

Rollback's retained resume phase owns Driver service through its exact Runtime
acknowledgement. `sessionTransitionOwnsDriverService` routes the host before
ordinary Driver update, including a latched close; the logically detached durable
owner is never updated through the generic path. The route relinquishes service
immediately when old identity/pause/readiness restoration acknowledges. The
existing checkpoint GPU restore leaf uses an admitted queued/ready resume across
multiple host-style turns to exercise that same production routing predicate.

The startup map size (`--map-size` / `game.map_size`) is 1024, 2048 or
4096 fine cells per edge. Interactive rendered games admit only 1024-square
worlds and default to 1024; 2048/4096 remain authoring/preview extents with the
general engine simulation APIs. Unsupported rendered candidate and checkpoint
bounds are rejected before candidate GPU preparation. Explicit per-world bounds
travel through generation, prepared descriptors, grid/particle state and
checkpoint formats; maximum-stride chunk identities remain stable. Smaller maps
retain the same physical cell and actor scale.

The Workshop Map size combo owns a session choice initialized from startup.
Changes invalidate compiled validation and previews while preserving authored
bytes, undo history and source epoch. Preview and Start New Game compile the
selected extent; later New Game uses that owned authored snapshot's extent.
Returning to a retained game or restoring a checkpoint keeps its saved bounds.

Simulation tools share the existing world-owned pointer gesture. Push and pull
apply a held radial acceleration; spawn and destroy admit one owned particle
inventory stroke per press. The tool context configures radius, acceleration,
spawn count and catalog particle material. Startup defaults are available through
`--tool-radius`, `--tool-strength`, `--spawn-count`, `--spawn-material` and
`game.tool_radius_m`, `game.tool_acceleration_m_s2`, `game.tool_spawn_count`,
`game.tool_spawn_material` in TOML/environment. UI edits are session values.
Force is cleared on release, cancellation, focus loss and tool/world changes.
