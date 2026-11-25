# Display switching interface (panel integration)

All calls below are application/main-native-thread calls. The panel owns drafts,
confirmation state and injected-time countdown; it never calls window services
or the renderer. No borderless mode, present-mode enum or image-count control is
advertised.

## Schema

`DisplaySettings::describe()` is the authoritative metadata/CLI visitor. New
properties are runtime-editable, allowed from all configuration sources and
persistable:

| Canonical key | C++ member/type | Default / interpretation |
|---|---|---|
| `display.window_mode` | `EDisplayWindowMode m_window_mode` | `windowed`; domain is `windowed`, `fullscreen` (exclusive) |
| `display.monitor` | `std::string m_monitor` | `"auto"`; otherwise an exact, unambiguous enumerated name |
| `display.width` | `u32 m_width` | `0` |
| `display.height` | `u32 m_height` | `0` |
| `display.refresh_hz` | `u32 m_refresh_hz` | `0` (platform default, **not** known refresh) |

Dimensions must both be zero or both positive and fit native signed integers.
Windowed mode cannot request refresh. Zero dimensions select the monitor's current
exclusive resolution, or retain windowed geometry; returning from fullscreen
restores the last windowed geometry when available. Explicit exclusive
resolution/refresh must match an enumerated mode. Refresh absence in a capability
or observation is unknown and never proves support for an explicit Hz request.

Monitor names are preferences, not stable hardware identifiers. Duplicate names
are rejected as ambiguous; `auto` is reserved for primary-monitor selection.
Preferences are revalidated at request time and again immediately before native
apply/rollback. An absent preference fails visibly; it is not silently substituted.
No native monitor handle appears in the schema or serialized document.

## Panel-facing API

```cpp
Expected<DisplayCapabilities> Application::displayCapabilities() const;
Expected<WindowDisplayGeometry> Application::displayWindowGeometry() const;
std::error_code Application::requestDisplaySettings(
    config::Resolved<DisplaySettings> candidate, config::Diagnostics &diagnostics);
const DisplayController &Application::displayController() const noexcept;
std::error_code DisplaySettings::validate(
    const DisplaySettings &settings, config::Diagnostics &diagnostics);
std::error_code validateDisplaySettings(
    const DisplaySettings &settings, const DisplayCapabilities &capabilities,
    config::Diagnostics &diagnostics);
std::error_code DisplayController::begin(
    config::Resolved<DisplaySettings> candidate, const DisplayCapabilities &capabilities,
    config::Diagnostics &diagnostics);
```

The existing one-argument request/begin overloads remain compatibility adapters.
Use the diagnostic overload for user-facing rejection details. The pure
controller never enumerates services; inject the owned capability snapshot.

`DisplayCapabilities` owns `m_monitors` (name, primary flag, current mode and
available modes), `m_window_changes` and `m_exclusive_refresh`. Each
`DisplayModeCapability` contains `u32 m_width`, `u32 m_height` and
`std::optional<u32> m_refresh_hz`. Capability enumeration failure is an error,
not an empty list presented as successful enumeration. With no window service,
the successful view has no monitors and both support flags false.

`WindowDisplayGeometry` owns position, logical window size, framebuffer size,
optional observed exclusive refresh, `m_fullscreen` and an observed monitor name.
Windowed monitor/refresh observations are unavailable (empty name / nullopt),
not guesses about which physical monitor overlaps the window. Geometry may
already reflect a pending OS change; only the controller's acknowledged revision
is committed configuration. Query failures remain errors.

## Apply, Keep and Revert

1. Capture the previous `controller.resolved()` before applying a disruptive draft.
2. Resolve runtime assignments through the configuration visitor, then submit
   the owned candidate with `requestDisplaySettings(candidate, diagnostics)`.
3. Show pending state until the matching acknowledgement publishes a new
   `resolved().m_revision` and the transaction is idle. Queuing is not success.
4. Start the caller-owned injected-time confirmation countdown **after** this
   successful acknowledgement. Keep only dismisses that confirmation; no second
   engine operation is needed.
5. Revert/timeout submits the captured prior values through the same request API
   (or a newly resolved runtime layer with those values). It is another
   acknowledged transaction, not a game-side `setWindowMonitor` call. Do not
   overlap it with an outstanding transaction. A failed revert remains an error.
6. Save only acknowledged committed values, using persistability metadata. Never
   save native geometry telemetry or a monitor handle as configuration.

The executable's combined startup/draft schema must project **all nine** display
descriptors and values; `displayCliOptions()` itself automatically visits all
nine. Game/panel projection and controls are a separate integration lane.

## Coordination and service contracts

After suspending admission and draining the existing reservation ledger,
Application applies native window intent once per transaction on the main thread.
The returned **framebuffer** extent and vsync travel together in the existing
`RenderSurfaceRequest`; only the owner lane reconfigures the surface. Full control
queues leave the candidate visibly unsubmitted and do not repeat native apply.
Matching transaction ID, generation and window lifetime guard acknowledgements;
only success publishes configuration/provenance/revision. The existing suspended
completion pump remains responsible for progress without another client frame.

Failure restores the captured actual prior native mode/geometry, then sends the
restored extent and committed vsync through the same lane path. A failed native
restore reports an unavailable/degraded observation and its restoration error;
it cannot be mislabeled as a usable committed candidate. Shutdown cannot simply
discard a candidate after native mutation: cancellation schedules restoration,
and existing owner-lane handoffs attempt to settle it before backend quarantine.
Unsettled/failed shutdown restoration is retained as an operational error.
Recreated windows are never targeted with an old transaction's restoration.

At quiescent editor startup, native intent is validated/applied before the first
surface exists. Its resulting geometry feeds first surface creation on the owner
lane. Failed initial apply follows ordinary initialization rollback.

The service seam is:

```cpp
bool IWindowService::supportsDisplayWindowChanges() const noexcept;
bool IWindowService::supportsExclusiveRefresh() const noexcept;
Expected<WindowDisplayGeometry> IWindowService::displayWindowGeometry(const Window &) const;
Expected<WindowDisplayGeometry> IWindowService::configureDisplayWindow(
    const Window &, const Monitor *, const int2 &position, const int2 &size,
    std::optional<u32> refresh_hz);
```

Null monitor means windowed; nullopt refresh means native default. Unsupported
services return `operation_not_supported` and advertise neither capability.
GLFW implements both modes and optional exclusive refresh with
`glfwSetWindowMonitor`, then queries authoritative geometry/refresh. The original
error-reporting `setWindowMonitor` API remains compatible but is **not** the
panel's switching API.

## Retained live picture controls

Pixelization (`game.pixel.scale`, P1..P8, default 3), sky hour
(`game.world_light.sky_hour`, -1 black boundary), and the lighting diagnostic
(`game.world_light.diagnostic`, off default) are live session
values pushed to the render owner every frame. Post settings keep their existing
`game.post.*` domains/defaults. None of these edits joins the switching draft,
Apply, Keep or Revert; Save persists the live values and Reset restores the
factory defaults for lighting/post only (live pixelization is saved but is not
part of Reset). Sky/diagnostic/post edits ride the next rendered frame and never
reset world lighting or temporal screen history. The diagnostic overlay is drawn
after post-processing and before native UI; it decodes published data read-only
with the captured camera and uses the fixed inspection display curve
`max(RGB,0)/(1+max(RGB,0))`, not scene exposure.

The editor uses HRC. Old settings files may still contain `game.world_light.transport`,
`game.world_light.cascade`, or `jump`/`cascade` diagnostic values. Loading
ignores the two keys and maps the retired values to `off`; Save writes only the
current fields. The retired options are not valid on the command line.

### Visual issue screenshots

The **Performance** panel ends with a **Visual reproduction** section: a
copyable record with the qualified world profile, decimal and hexadecimal
seed, native map edge and metres per cell, camera origin X/Y in metres, and
orthographic half-height in metres, followed by **Save screenshot (PNG)**. The
button captures the presented frame with its overlay and UI and is disabled
until that one-shot request settles; a ready capture shows the selectable
**Saved PNG** path, and a failure leaves a short notice. The **Debug** menu
carries the same one-click **Save screenshot (PNG)** shortcut. The block is
assembled by the caller from the active colony, grid and camera; the widget
never invents a value and prints `unavailable` where one is missing.

The game creates `captures/` beside the executable on demand. Names use UTC,
a filesystem-safe profile token and the decimal seed:
`ppr-2026-11-25-012345-default-frontier-s42.png`. On a PNG name collision a numeric suffix
is appended; existing files are never replaced. The same-stem `.txt` sidecar is
UTF-8, with `path    = <absolute PNG path>` followed by the five reproduction
lines (`world`, `seed`, `edge`, `camera`, `zoom`) and a final newline. If the
sidecar fails, the game reports the PNG path and error, and removes the newly
written PNG; any rollback failure is also logged. The `screenshot saved` info
record remains available in builds that include info logging, but is not
required to find the capture. This is independent of the display settings draft.
Runs with a CLI `--capture-frame` destination or the automated display exercise
reserve the shared capture slot and disable the button.

## Automated display exercise

`app.game --exercise-display --exercise-output=DIR` is the permanent real-window
exercise for the retained controls. It uses the ordinary Lighting Lab profile at
1024, the real window, and an isolated `user-settings.toml` inside `DIR`; it
never loads or writes the user's picture-settings file. Any explicit command
line/environment values are reported as resolved baseline assignments so an
explicit override cannot silently stand in for a tested live value.

The game-owned `game.display_exercise` driver is an injected-time asynchronous
state machine advanced by production action results, real window events and
bounded deadlines. It emits typed panel/window intents one at a time:

- `Apply`/`Keep`/`Revert`/timeout/`Reset`/`Save` through
  `Application::requestDisplaySettings` and the same `ColonyIntent` dispatch the
  Display panel uses; no renderer setter, GUI click, mocked window or second
  settings policy exists.
- Live pixelization, sky, diagnostic and post edits through the same
  session values the panel writes, followed by a fresh presented frame stamped
  with the post-edit live revision. Diagnostic changes additionally require the
  matching C-stage inspection stamp.
- `Display::reset_lighting_post` for the live Reset action, and ordinary
  `iconifyWindow`/`restoreWindow` for minimize/restore. Quit uses the production
  quit intent and requires the ordinary drain to complete.

A display acknowledgement advances only when the resolved revision moved, the
transaction is idle, the host consumed its acknowledgement watch and the
committed window/policy values match the requested draft. A matching-value
acknowledgement without a fresh actual-present frame does not advance either: a
window change must present at least the acknowledged surface generation. A stale
or mismatched acknowledgement never completes a case or starts another action,
and an outstanding native transaction never overlaps a new trial.
Keep/Revert timeout starts only after that matching acknowledgement; the timeout
case waits for the real production confirmation timer and its revert. Every Keep
requires the trial to be disarmed and a fresh presented frame with unchanged
committed values, so a late revert cannot masquerade as a kept trial. Reset that
arms a trial is completed only through its follow-up Keep; a case cannot finish
with an armed confirmation.

The ordered case groups are baseline load/present, windowed 1280x720 / 1919x1079
/ 1921x1081 / 640x481 plus the platform minimum and three odd/even pairs,
pixelization P1/2/3/8 (including 1919/1921 at P2), exposure/bloom boundaries,
sky -1/0/12/23 and every retained diagnostic, pacing/cap/VSync/throttle,
fullscreen at discovered monitor modes plus primary resolution/refresh
boundaries, disruptive Apply+Keep / Apply+Revert / Apply+timeout / Reset / Save /
isolated resolver reload / invalid-draft rejection, and two real minimize/restore
cycles followed by quit. Actual monitor modes are discovered; requested logical
window sizes are recorded separately from observed framebuffer extents and all
pixelization checks recompute and record exact
`R=ceil(W/P)`, `S=ceil(R/2)`, `B=2*S` from the actual observed framebuffer and
require the accepted reconstruction history to have reset with that exact
presentation grid and unchanged world identity. `ReconstructionPass::historyStamp()`
publishes that value-only committed role (world, grid, index, phase, reset,
frame); no image readback or derived grid-change claim substitutes for it.

Deadlines are 10 s per transition after readiness, the existing confirmation
duration plus 10 s for rollback, 180 s for initial world admission and 900 s for
the whole run. A miss preserves state and reports `incomplete`; capability
absence is `unsupported`; contradictory advertised support or a failed operation
is `failed`. Overall `passed` requires every applicable case and clean shutdown.
`display-exercise.json` (schema version 1) is written incrementally and
atomically with binary/source identity, capabilities, ordered cases, the tested
action and requested values, observed/final logical and framebuffer extents,
fullscreen monitor/mode, acknowledgements, exact presentation grids, history
reset/role, trial armed/kept evidence, per-case timestamps, images and cleanup.
Discovered fullscreen cases are inserted in group 7, identical modes are
deduplicated with the covering case named, and a retained odd window is recorded
with its rationale. The output directory must be fresh (non-empty/stale
directories are rejected) and must not equal the executable directory, so the
exercise can never overwrite the user's picture-settings overlay. `display-exercise.log` and
PNG captures are retained beside it. Exit codes are 0=passed, 1=failed,
2=invalid invocation, 3=incomplete-or-unsupported. Screenshots support owner
inspection; they are not automated visual approval.
