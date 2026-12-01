# Game design constraints

`app.game` demonstrates PPR through a 2D colony sandbox. Players explore seeded
caves and biomes, excavate terrain, and build in the same cell-based world.
The design centers on the consequences of those edits: loose solids and liquids
move through the altered terrain, light responds to changing obstructions, and
planned heat transfer will depend on each material's physical properties.

## Camera and rendering

- **Whole-map to cell-level zoom is ordinary play.** Players can pan, zoom
  continuously in either direction, or jump to another part of the map while
  simulation and editing continue. A view change alone must not require
  prewarming or rebuilding a world cache before drawing the new view.
- Keep terrain, matter, and world-lighting data in world space. Key their
  preparation and invalidation to the world and actual input changes, such as
  terrain edits, particle publications, or light changes. Per-view visibility,
  level-of-detail selection, sampling, and screen-space history are legitimate
  frame work. They must be able to draw from the published world state without
  waiting for the camera to settle. One-time world setup and reusable material
  tables are compatible with this requirement. Screen pixels, terrain cells,
  and particle samples have different scales; zoom does not change the
  simulation resolution.
- **Lighting is dynamic, including indirect light.** Edits and moving matter
  can change occlusion and light transport; emitters can change independently
  of terrain. Off-screen changes can affect the visible result. A budgeted or
  temporal approximation must account for those dependencies and say when a
  change reaches the picture under sustained updates. The viewport is a
  projection of the world, not a boundary for light transport.

## Terrain, matter, and heat

- **Terrain can change repeatedly during play.** Digging, construction, and
  future erosion can change the same terrain while particles collide with it.
  Designs must handle edits at chunk seams and outside the current view.
  Collision and rendering must agree on the terrain boundary. When derived
  data updates asynchronously, identify the revision each reader uses and
  retain pending presentation updates until the matching revision is consumed.
- **Materials have physical state.** The intended cell-scale world model
  tracks which element is present, how much mass is there, and its thermal
  state (temperature/energy). Material identity can vary from cell to cell.
  This describes the physical model; it does not prescribe a storage layout
  or equate particles with terrain cells.
- **Today:** the terrain grid stores material IDs and temperature; moving
  particle records carry material, mass, volume, and temperature. The resident
  GPU PB-MPM solver advances liquids and moving solids, including deformable
  solids, against editable terrain. Gas particles are represented in the
  inventory but have no live solver. Temperature drives visual effects today;
  that is separate from heat transfer.
- **Planned:** solve the heat equation using per-element physical properties
  such as conductivity and specific heat. A thermal design must explain how
  energy is accounted for across terrain and moving matter as mass moves or
  changes representation, and what the boundaries and heat sources are. The
  solver, discretization, and gas coupling remain design decisions.

## Reviewing a proposal

Use the existing exercises for the behavior they check:

- [Display exercise](../lib/engine/app/DisplayControls.md#automated-display-exercise)
  (`--exercise-display --exercise-output=DIR`) checks real-window transitions,
  framebuffer-driven pixelization and reconstruction history, and presentation
  after live sky, diagnostic, and post-processing changes. Pixelization changes
  the screen sampling grid; the exercise does not script camera zoom or terrain edits.
- [Worldgen acceptance](worldgen-content.md#bounded-interactive-acceptance-command)
  (`--worldgen-acceptance`) checks that a bounded pan/zoom with simulation paused
  draws without terrain or resident-table uploads, and that a two-cell seam dig
  reaches presentation.

For affected paths, cover what's left: repeatedly pan and zoom from whole-map
to cell scale while simulation runs; cut repeatedly across a chunk seam while
particles meet the edited terrain; and change an off-screen occluder or emitter
that affects visible indirect light. Explain what work each change triggers,
which published revisions readers see, and what bounds work and update latency
under sustained edits. Surface any proposed relaxation as a product decision.

See the [game integrations](../game/codemap.md), [matter solver](../lib/engine/matter/codemap.md),
and [rendering implementation](../assets/shaders/codemap.md) for current ownership
and code entry points.
