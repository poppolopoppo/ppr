# Live session pacing — 2026-12-14

## Released-scene redraw pilot

The renderer can finish a partial live sample once using accepted actor
offsets and GPU position pairs while the writer owns the next tick.
An unconditional stationary redraw pilot reached 53.7 pictures/s but
only 30.5 ticks/s at 2× (28.490→44.901 s). Optional redraws now require
measured simulation throughput within one tick/s of target, ramping the
allowance by five redraws/s per second. A changed camera still follows
the normal redraw path.

Budgeted pilot, same 4K workload as below, using the **500→1000 marker
window for all columns**, before the reconstruction snapshot correction
and tool overlay extraction:

| Mode | Marker times (s) | Ticks/s | Boundaries/s | Pictures/s | Picture p95 (ms) |
|---|---|---:|---:|---:|---:|
| 1× | 23.455→40.124 | 30.0 | 30.1 | 66.2 | 30.8 |
| 2× | 18.801→28.675 | 50.6 | 33.3 | 38.9 | 34.7 |
| 3× | 17.380→30.851 | 37.1 | 32.8 | 32.8 | 34.7 |

These are picture IDs, not verified changes in pixels. The two higher
speeds missed their targets. The 3× run was slower than 2× even though
optional redraws require 89 ticks/s. Warm HRC medians varied across
runs and the shared desktop was active. This does not isolate a cause.

## Earlier baseline: one joint game clock

1×, 2× (default) and 3× request 30, 60 and 90 joint ticks per wall
second. A successful tick advances the world 1/60 s: one Box2D step and
eight 1/480 s PB-MPM substeps. The GPU verdict and install now share a
lane callback. There is no multiple-tick particle batch or automatic
downshift. The injected-clock resident test verifies 0.5/1/1.5 game
seconds per wall second and checks publication counts and speed changes.

Linux/Vulkan, RTX 2080, Release, serial runs, desktop GPU activity present:

```sh
PPR_FRAME_TRACE=1 out/build/clang-rel/game/app.game --game-speed 2 \
  --display.width 3840 --display.height 2160 --worldgen-profile lighting_lab \
  --display.pacing uncapped --no-focus-throttle --repro-ticks 1000
```

Use the default for 2× and repeat with 1 and 3. Simulation rates use the
500→1000 commit markers. Presentation uses seconds 4–10 after the first
`presentC phase=return reason=presented`. Count changes in `boundary_sequence`
on those rows to distinguish fresh world states from repeat presents.

The 3840×2160 window used a 1280×720 resolved picture. Measurements after
the component split, interpolation and wakeable repeat-frame pacing:

| Mode | Marker times (s) | Ticks/s | Presents/s | Distinct world states/s | World interval p50/p95 (ms) |
|---|---|---:|---:|---:|---:|
| 1× | 23.166→39.821 | 30.0 | 76.2 | 30.2 | 34.9 / 48.8 |
| 2× | 15.245→23.671 | 59.3 | 59.8 | 33.7 | 32.0 / 34.4 |
| 3× | 15.041→23.099 | 62.1 | 57.7 | 33.3 | 32.2 / 35.2 |

Distinct picture IDs changed 54.8/34.5/33.3 times per second. These are
not counts of visibly different pixels. Fresh live scenes sample the last
two captured releases, using a delay bounded by half a nominal wall tick
and half the observed sample interval. The GPU pack stores both unblended
centres separately from simulation and temporal reconstruction. Retained
pictures still repeat. An expired solver view is never used as history.
The renderer snaps on metadata replacement, including births and removals.

As a cross-check, filtering the same trace by the 500→1000 marker window
instead gives 30.1/34.2/33.4 boundary changes per second, with p95 gaps
of 48.2/34.8/35.0 ms. Picture changes in that window are 59.2/36.2/33.4
per second with p95 gaps of 32.7/34.7/35.0 ms. At 1× a second scene can
sample the same tick again; at 3× these traces show one picture per
displayed boundary.

With the same workload and a 320×180 window, 2× reached 60.0 ticks/s
(14.926→23.261 s) and 3× reached 78.1 (12.948→19.351 s). The 3× gap
narrows at low resolution but remains measurable. This comparison does
not isolate the solver, lighting, queue waits or other desktop GPU use.

Linux Release validation: all 34 selected CTest entries passed, including
four GPU validation entries. The separate `--worldgen-acceptance` runs
for `frontier` and `hollows` (seed 42) both printed PASS.

Nsight Systems `graphics_api_summary` on two 2 s Vulkan traces starting
13 s after process launch (`ppr-smooth-before`, `ppr-smooth-current`)
recorded 244→113 `vkQueuePresentKHR` and 439→358 `vkQueueSubmit` calls.
Both timed captures ended by signal (143) after writing the reports.
Nsight reported unavailable VSync and possibly incomplete Vulkan events.
These are API counts, not GPU time savings or proof of a bottleneck.

The previous clock-only sweep follows for comparison. Single runs on a
shared desktop are variable. The new 2× and 3× fresh-state intervals were
more regular in this sample. The 1× p95 was worse; 3× missed its 90 Hz
target, and the archived ~41 distinct releases/s is still higher.

| Mode | Marker times (s) | Ticks/s | Presents/s | Distinct world states/s | World interval p50/p95 (ms) |
|---|---|---:|---:|---:|---:|
| 1× | 23.595→40.269 | 30.0 | 106.0 | 29.7 | 36.3 / 42.8 |
| 2× | 16.608→26.120 | 52.6 | 128.3 | 25.8 | 35.9 / 49.3 |
| 3× | 15.506→23.952 | 59.2 | 137.8 | 20.2 | 48.6 / 60.3 |

An earlier 2× pilot showed 157.7 presents/s but only 18.5 distinct
world states/s (p95 62.9 ms). Reserving every release yielded 37.2
states/s but only about 40 ticks/s. The latest policy reserves opportunities
30 ms apart, with the display period as a lower bound. While a tick is in
flight, the pacer allows up to 25 ms between client updates, rechecking
service readiness and waking for a fresh release.

## Earlier experiment: batched PB-MPM (superseded)

The automatic downshift described below was removed. Repeat the 4K command
below with `--game-speed 1` through `--game-speed 4` and `--repro-ticks 1000`.
The 60 Hz session turn advances Box2D once and submits one particle batch,
independently of render pacing. Each particle tick advances game time by
1/60 s on commit. Elapsed times here are log timestamps in seconds, from a
single serial sweep on the RTX 2080 with 12,288 particles and K5.

| Mode | Substeps/turn | Target ticks/s | First marker | Tick 1000 | Measured ticks/s |
|---|---:|---:|---:|---:|---:|
| 1× | 8 | 60 | 500 at 11.078 | 19.470 | 59.6 |
| 2× | 16 | 120 | 500 at 9.068 | 15.587 | 76.7 |
| 3× (default) | 24 | 180 | 501 at 8.265 | 14.026 | 86.6 |
| 4× | 32 | 240 | 500 at 7.578 | 12.787 | 96.0 |

The first 4K sweep, reserving a presentation whenever a batch finished,
gave 37.1/63.8/83.2/91.4 ticks/s. The current policy allows overdue work
to continue between capture opportunities. It still honors an outstanding
frame's world lease. Times are observations, not guaranteed rates.

For a separate 320×180 diagnostic run at 3× with `--worldgen-report
--repro-ticks 501`, the solver recorded 167 signals for 501 ticks. The last
60 batches took 1,066.73 ms of GPU time (17.78 ms/batch), including 878.21 ms
in fused stages (14.64 ms/batch). This exceeded the 16.67 ms budget even
before presentation. The measurements include timestamp instrumentation.

With `PPR_FRAME_TRACE=1 --repro-ticks 1500` at default 3×, the intervals
from ticks 501 to 1500 yielded 97.5 ticks/s at 320×180 and 91.3 at 4K.
The 4K present-return window described below yielded 103.2 presents/s,
p50 10.67 ms, p95 20.43 ms, p99 30.09 ms. The previous 1× run below is a
different workload. Neither the fast-mode throughput targets nor earlier
presentation cadence were achieved on this host.

## Earlier experiment: automatic downshift (superseded)

Linux, RTX 2080, `clang-rel`, Lighting Lab, contact off, real display.
The restored source checkpoint ends at `a60960df`. This follow-up covers the
game-side clock and joint tick boundary, not a change to the solver.

### Committed tick rate

Run `out/build/clang-rel/game/app.game --worldgen-profile lighting_lab
--display.pacing uncapped --no-focus-throttle --display.width W
--display.height H --repro-ticks N` serially, with no tests running.

At the checkpoint, 1,000 vs 2,000 ticks took 23.888 vs 37.133 seconds
at 320×180 and 25.377 vs 39.709 seconds at 3840×2160. The differences
give 75.5 and 69.8 ticks/s for a 180 ticks/s request. These are separate
processes and include run-to-run startup and shutdown variance.

For the downshift build use `N=2000` and compare the `Repro tick committed`
timestamps within each process. This excludes startup, initial rate
selection and final capture. The default 3× request settled at 1× in both
runs. Times are seconds since logger startup.

| Resolution | 500 | 1,000 | 1,500 | 2,000 | Ticks/s, 500–2,000 |
|---|---:|---:|---:|---:|---:|
| 320×180 | 10.015 | 18.340 | 26.687 | 35.004 | 60.03 |
| 3840×2160 | 10.040 | 18.371 | 26.713 | 35.056 | 59.96 |

This demonstrates a stable 1× on this workload, not 180 ticks/s. Below
real time the selector has no slower mode. The reported completion rate
can fall below 60. An explicit selection retries a faster mode.

### Presentation cadence

Set `PPR_FRAME_TRACE=1`, use the same uncapped 4K command with
`--auto-exit 15` instead of `--repro-ticks`, and launch in a fresh writable
directory. Count `event=presentC phase=return reason=presented` from 4 to
10 seconds after the first such event. Compute adjacent timestamp
differences in milliseconds, sorted at integer ranks 50%, 95% and 99%.
These are application present returns, not physical scanout times.

| Runtime | Presents/s | p50 ms | p95 ms | p99 ms |
|---|---:|---:|---:|---:|
| Archived `fb816633`, first | 203.7 | 3.69 | 12.57 | 14.32 |
| Restored checkpoint | 164.0 | 6.51 | 11.12 | 12.84 |
| Session pacing, first | 194.2 | 3.88 | 12.75 | 14.48 |
| Archived `fb816633`, second | 165.5 | 5.05 | 11.63 | 12.94 |
| Session pacing, second | 193.3 | 4.00 | 12.79 | 14.48 |

The archived baseline varies substantially. The new runs are within its
throughput range, with slightly longer tail intervals. This does not
establish a rendering speedup or a reduction in hitching.
