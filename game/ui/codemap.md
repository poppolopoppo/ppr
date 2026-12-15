# game/ui/

## Responsibility

Game-owned ImGui presentation and its driver adapter. The gameplay host owns
simulation, camera mapping, transactions, cancellation and descriptor I/O. It
supplies synchronous presentation data and applies returned typed actions after
drawing. Engine UI continues to own ImGui lifecycle, input routing, static font
publication and detached GPU rendering.

Particle inspection uses explicit demand snapshots. Pinning a cell asks the
host to freeze and capture the current joint tick while UI/rendering continue.
The model reports snapshot availability and tick; after resident evolution it
does not interpret unavailable coordinates as an empty particle cell. Terrain,
authored metadata and agent inspection remain live without a particle mirror.

The Display window keeps the disruptive switching draft/transaction separate from
its live picture controls. Pixelization, sky hour, the retained lighting diagnostic
(`off`, `probes`, `source`, `occupancy`, `jump`, `cascade`) and the cascade atlas
level edit the caller's session values immediately; post settings keep their
approved domains/defaults. The panel states the diagnostic mappings (including the
inspection curve and jump colors) as inspection-only readouts, never scene
exposure, and never folds them into Apply.

## Navigation

| Module | Files | Responsibility |
|---|---|---|
| `game.ui` | `Game.UI.cppm/.cpp` | Initially viewport-fitted utilities with optional maximum constraint; ribbon world inset; modal actions; frontend capture; background drawing of projected feedback |
| `game.ui.model` | `Game.UI.Model.cppm/.cpp` | Resolves only queried cells, nearby agent and scalar world report from the driver into reusable `ColonyPresentation` storage |
| `game.colony.panel` | `ColonyPanel.cppm/.cpp` | Top simulation/management ribbon and Menu Quit; compact tool rail with native Build popup; left Colony/selection/tool context; independently visible Performance; native utilities |
| `game.colony.worldgen_panel` | `WorldGenPanel.cppm/.cpp` | Single workspace titled `Authoring Workspace###Worldgen Workshop`: File/Edit/View/Help menu bar, status line and pack toolbar; wide left preview-settings column plus editor and full-width asset strip, narrow Assets/Editor/Preview pane tabs; nested-property search matches keys, paths and values; descriptor-backed numeric controls pair a range slider with a typed exact entry clamped to the schema domain; deferred edits/selection and typed Start/Return/Quit |
| `game.colony.asset_browser_panel` | `AssetBrowserPanel.cppm/.cpp` | Embedded virtualized glyph grid with native multiselect, sorting, box selection and zoom; returns stable AssetKey without descriptor I/O/separate windows |
| `game.tests` | `Game.UI.Tests.cpp`, `AssetBrowserPanel.Tests.cpp` | `game/ui` geometry/capture/independent-window/native-menu/rail intents and workspace resize/edit-to-tile/identity/action contracts; `game/asset_browser` grid/order/zoom contracts |

The retained `game.colony.*` module names keep consumers stable after the file
move. Both executable providers are registered explicitly in
[`../CMakeLists.txt`](../CMakeLists.txt).

The existing [`Checkpoint.Tests.cpp`](../colony/checkpoint/Checkpoint.Tests.cpp)
restore fixture also tests production-model unresident metadata/nearest-agent
preservation and invalid-coordinate rejection without generating a world.

## Panel chrome

Every decorated panel has exactly one header: its window title bar. The heading
face is pushed only around `ImGui::Begin`/`BeginPopupModal` by
`ui::WindowTitleFont` and restored immediately after, so the body never inherits
it. The colony ribbon, tool rail, cursor Inspector and floating performance
widget use `NoTitleBar`/`NoDecoration`; they render no header and do not
construct the guard. Title bars use the accent-yellow tokens with ink text,
window bodies use the cream `kRaised` surface, borders use ink, the menu-bar
background matches the window body, and container/control rounding are both 2.

`ui::helpMarker(const char *)` in
[`App.UI.ImGui.cppm`](../../lib/engine/app/ui/App.UI.ImGui.cppm) is the shared
Font Awesome `?` affordance. It draws on the icon-merged body face and carries
its explanation in the hover tooltip. Panels use it for control documentation;
data, status, error, section-header and field-label text remain visible.

The tool rail shows all eight tool buttons without scrolling at normal and
short viewports, down to the supported no-scroll minimum of 480×320. The Build
button opens the build menu (Wall, Lamp, Demolish); the lamp tool is selected
there and never gets its own rail button. Selecting tools or expanding their
context leaves the rail geometry unchanged.

The Workshop preview settings include a 1024/2048/4096 Map size combo, defaulting
to the startup selection (1024 normally). The labels mark 2048/4096 as
preview-only and the workspace states that rendered games use 1024-square maps;
Start is withheld for a larger extent. Shrinking the map clamps the crop origin.
The control is disabled during owned work or publication; accepted changes
revalidate preview and new-game compilation without resizing a retained game.

## Lifetime and cost

`ColonyPresentation` copies scalar and queried-cell values. Its names and the
driver's panel-safe, per-tick `AgentSummary` span are borrowed only for the
following synchronous draw. No tick or action dispatch occurs during that call,
and no borrow enters detached render packets. Feature-name storage and projected
feedback storage retain capacity between frames. The adapter keeps no driver
pointer. Aggregate `Game.UI.Model`, `Game.UI.Draw`, `Game.UI.ProjectFeedback` and
`Game.UI.Feedback` profiler scopes distinguish these phases without per-item
instrumentation.

World work vocabulary is declared independently in
[`../colony/WorldProgress.cppm`](../colony/WorldProgress.cppm), re-exported by the
existing WorldJob provider. Presentation does not import the application host.

The current design follows the warm Site Office palette and standard ImGui
controls. Only the full-width ribbon reserves an entire edge; finite native
windows use existing capture and background-gesture routing. The former right
inspector and colony bottom strip are removed; their supported controls/feedback
live in the left context. A selected tool is the only thing that makes the
Colony/Tool context panel visible; rail deselect, the window close control or Esc
returns to no tool. Inspect uses its cursor read-out, and Menu > Colony selects
Inspect with the management view. Notices are stored and rendered when that
panel is open but never make it visible. Hiding the panel preserves active-tool
and notice feedback for the next open. F3 toggles Performance independently.
Native close and Menu Quit use the host-owned dirty transition and asynchronous
drain path.
The Performance window embeds the existing engine timing plots through a
synchronous const borrow of the host-owned widget; there is no separate graph
overlay over the colony/tool context. Sampling continues while hidden.

Default typography is Pixelify Sans 400/600, Big Shoulders Display 700 headings
and a 12 px Pixelify binding for the compact Inspector read-out, with Font
Awesome merged into body only. Reacquire face pointers each draw.
Font/backend ownership and deferred dynamic-texture work are recorded
in the [visual refinement plan](../../docs/plans/imgui-ricing-plan.md).

`drawWorldProgress` returns the typed action and whether `BeginPopupModal`
actually began this frame, including the logically closed branch that calls
`CloseCurrentPopup` and balances `EndPopup`. The game observes that draw fact
locally for final-frame capture eligibility; closing progress does not erase
already emitted title/background geometry from the current UI packet.

The showcase top bar's service-door controls emit `toggle_service_door` and
`cancel_service_door`; the UI never changes cells/colliders or lighting directly.
Read-only view flags expose committed closed state, pending ownership and whether
activation is still reversible. Other tools retain their existing admission.

The same showcase ribbon now emits `toggle_service_lamp` for the mounted amber
lamp. Its label follows committed Driver state; both door/lamp buttons are
disabled during the shared publication, with the same cancel intent labeled
"Cancel bay change". UI never mutates catalog emission, cells, colliders or field
resources. Other profiles retain their existing ribbon behavior. The existing
CPU native-menu interaction leaf exercises both lamp labels, pending inhibition
and an ordinary-world view on the same ImGui context.

The explicit lighting showcase service-bay transaction also relocates the amber lamp
between native slots x30..31 and x37..38 at y16..17. Candidate cells, immutable
optical labels and committed typed position share the exact activation revision.
The panel exposes a pending-disabled Move lamp action with destination label;
the existing lamp-check route captures ON/OFF/ON, forward movement and reverse
movement with matching-present timing receipts.
