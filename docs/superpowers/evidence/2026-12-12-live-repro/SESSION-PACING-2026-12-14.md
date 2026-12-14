# Live session pacing — 2026-12-14

## Post-cleanup Release comparison

`6c67dd52` versus `origin/main` at `aee26778`, Linux `clang-rel`,
Lighting Lab overview, `--display.pacing uncapped --width 1920
--height 1080 --no-focus-throttle --exit-after 23`, local `--game-speed 2`.
ABBA order, `PPR_FRAME_TRACE=1`, [1,8) seconds from the first successful
return. XWayland reported (300,120) and the requested extent in all four
runs. `xdotool search --onlyvisible` did not find the client during these
runs. Compare host return timings only; visibility and scanout are unknown.
No trace loss. Baseline lacks the joint commit event.

| Build | Returns/s | Interval p95 / p99 ms | Distinct boundaries/s | Boundary interval p95 ms | Commits/s |
|---|---:|---:|---:|---:|---:|
| Baseline | 257.0 | 6.67 / 8.41 | 48.1 | 27.67 | — |
| Local | 154.9 | 15.84 / 17.49 | 59.6 | 24.91 | 60.0 |
| Local | 157.1 | 15.61 / 16.42 | 59.1 | 24.95 | 60.0 |
| Baseline | 251.3 | 6.91 / 8.62 | 45.7 | 27.62 | — |

Both local runs delivered 420 commits. First-return matches were 416
and 413, with mean latency 7.87 and 7.51 ms respectively. The two
baseline runs returned 2,463 retained and 1,095 fresh pictures in total,
versus 1,138 retained and 1,046 fresh locally. Of 662 local intervals
over 10 ms, 651 went from retained to fresh; every long interval included
at least one `frame_credit` denial. Baseline had four intervals over
10 ms. Denials also occur in short intervals and do not measure GPU time.
The uncapped regression remains a push blocker.

At 4K 3× in the same desktop state, Follow VSync delivered 58.6
commits/s with 11.44 ms mean acquisition; Paced 120 with VSync
delivered 59.7 with 10.95 ms acquisition. Both returned 58.6 frames/s.
Neither establishes a sustained 90 ticks/s. The different behavior
from the visible placement intervention below also means that window
coordinates alone do not establish presentation conditions.

The pre-cancellation-fix matrix passed 80 regular and 16 GPU validation
entries. After the fix, the seven focused entries, including the busy
activation cancellation regression, and Frontier and Hollows passed.
The display exercise passed 96 cases with zero failures. Both minimize,
suspension and restore sequences remained incomplete (exit 3).

## Matched latency, credit pressure and display placement

Linux `clang-rel`, Lighting Lab overview, `PPR_FRAME_TRACE=1`,
`--no-focus-throttle --exit-after 33`. Measure [1,25) seconds from the
first successful native present return, before the final capture pause.
Match each commit to the first successful return with the same owner,
world and boundary sequence, even if the return crosses the window end.
Match delayed `fence/drained` events to all successful surface returns
by frame and fence. The trace timestamp is delivery time. Fence columns
are mean host bounds from submit start, not exact GPU timestamps.
All 10,482 returns had ordered fence bounds; no trace records were lost.

| Mode | Returns/s | Matched/commits | Enqueue ms | Acquire ms | Commit → return mean / p95 ms | Fence bounds ms |
|---|---:|---:|---:|---:|---:|---:|
| 1080p 2× Follow VSync | 108.5 | 1378/1378 | 4.04 | 2.36 | 9.39 / 18.27 | 5.10–9.10 |
| 1080p 2× Paced 120, VSync off | 103.0 | 1440/1440 | 4.51 | 0.03 | 7.18 / 11.89 | 8.95–11.59 |
| 4K 3× Follow VSync | 106.6 | 1281/1281 | 10.56 | 0.03 | 12.99 / 16.21 | 14.24–16.21 |
| 1080p 2× Follow VSync | 118.7 | 1431/1432 | 5.10 | 1.04 | 8.75 / 12.36 | 5.72–9.63 |

At 4K, 99.7% of matched ticks saw a `frame_credit` denial between
commit and enqueue. Of 1,277 same-boundary fresh → retained pairs,
1,267 returned less than 1 ms apart (median 0.155 ms). Thus 106.6
returns/s included just 53.4 fresh pictures/s. The next committed state
usually waited for capacity; the acquisition call itself was short.
The host bounds alone cannot attribute a duration to a specific GPU pass.

Separate placement intervention: `--exit-after 48`, same binary and
settings within each run. Record XWayland client geometry by exact
window title (`ppr`), moving the test window at process seconds 18 and
28. On the 119.88 Hz primary at (300,120), 1080p 2× Follow VSync
returned 119.0/s in presentation seconds [4,7). On the 59.98 Hz
secondary at (4640,120), [13,16) returned 60.0/s. Back on the primary,
[22,25) returned 120.0/s. Commit → enqueue went 7.25 → 0.30 → 5.00 ms;
acquisition 0.10 → 10.06 → 0.98 ms; commit → return 9.78 → 16.07 →
8.13 ms. This reproduces a cadence switch without changing polling.
Earlier runs lacked geometry, so their individual switches remain
unattributed. At 4K 3×, moving from a straddling window (1680,392)
to the primary (300,120) and back to (1680,120) retained the long
enqueue delay (10.43 → 10.44 → 10.60 ms in the same windows).

## Retirement polling experiment — latency versus cadence

Compared `ca1f59cc` with a 500 µs rather than 2 ms idle lane wait
only while renderer submissions remained outstanding. Same two-frame
limit and CPU settlement plus GPU retirement conditions. Linux Release,
Lighting Lab overview, one pair per workload, zero lost trace records.
Use [1,8) seconds from first successful present except uncapped, where
both samples use [1,6): cold startup left only 6.6 s of active ticks
before the control's `--exit-after 23` capture pause.

| Mode | Returns/s, control → trial | Return p95 ms | Commits/s |
|---|---:|---:|---:|
| 1080p 2× uncapped | 127.2 → 132.4 | 17.83 → 17.12 | 60.0 → 60.0 |
| 1080p 2× Follow VSync | 119.1 → 87.6 | 17.23 → 22.89 | 59.6 → 52.0 |
| 4K 3× Follow VSync | 107.0 → 112.9 | 19.19 → 19.55 | 53.6 → 56.4 |

At 4K, median commit-to-live-enqueue time went from 10.12 to 9.52 ms
while `frame_credit` rejections rose from 4,733 to 9,952. These count
admission probes, not distinct blocked frames or time spent waiting.
After reverting, the rebuilt game matched the control executable byte
for byte.

Return intervals measure cadence. For a latency proxy, join each joint
commit by owner, world and boundary sequence to its first successful
present return. Join that frame ID to enqueue, lane claim and present
selection. This excludes input before commit and scanout after return.
Mean times in ms for 1080p 2× Follow VSync, all commits matched:

| Seconds | Poll | Commit → enqueue | Queue | Claim → present selection | Selection → return | Total | Returns/s |
|---|---|---:|---:|---:|---:|---:|---:|
| [1,3) | 2 ms | 4.85 | 0.01 | 1.86 | 1.47 | 8.20 | 119.5 |
| [1,3) | 500 µs | 4.41 | 0.04 | 1.77 | 1.98 | 8.20 | 119.5 |
| [8,16) | 2 ms | 5.45 | 0.04 | 1.98 | 1.19 | 8.66 | 119.2 |
| [8,16) | 500 µs | 0.66 | 3.15 | 1.80 | 10.45 | 16.06 | 61.6 |

The trial switched cadence mid-run. Earlier enqueue did not imply earlier
presentation. This pair cannot establish why the switch occurred or how
much of the enqueue delay was specifically retirement detection.

Reverse-order repeat (2 ms, 500 µs, 500 µs, 2 ms), 1080p 2× Follow
VSync, [1,8) seconds, `--exit-after 30`. All 1,468 commits matched;
zero lost trace records. Latency is commit to first present return.

| Poll | Returns/s | Matched | Mean ms | p95 ms |
|---|---:|---:|---:|---:|
| 2 ms | 66.1 | 322 | 14.73 | 24.56 |
| 500 µs | 62.0 | 326 | 15.91 | 25.00 |
| 500 µs | 117.3 | 411 | 10.19 | 13.52 |
| 2 ms | 116.9 | 409 | 9.93 | 13.89 |

Both intervals saw both cadences. The second 500 µs run fell from
120 returns in second 7 to 66 in second 8 without a settings change.
The large difference in the original comparison did not track the
poll interval. There is no consistent tail benefit to justify faster
polling. Separating GPU completion from detection requires timestamping
both for the same fence; these traces only show downstream effects.

Separately, Nsight Systems `retire.nsys-rep` captured four seconds of
4K 3× Follow VSync on the control. The timed capture stopped the game
with status 143. `frame_summary` found alternating long and short returns
(p95 23.014 ms). In the slowest interval (353, 25.371 ms),
`graphics_api_summary` reported five Vulkan workload rows totaling
20.323 ms; `thread_scheduling` reported 11.880 ms on CPU and 13.492 ms
blocked for RenderLane. These timelines can overlap. `callstack_summary`
had no blocked stacks and 18 of 21 lane samples had broken backtraces.
The capture cannot attribute the delay to a particular fence or pass.

## Vulkan acquisition experiment — rejected

Follow VSync, Lighting Lab, 12,288 particles, same camera and [1,8) s
trace protocol as below. Relinked the same Release objects with either
infinite Vulkan waits (control) or a 4 ms timeout on each VSync fence and
image wait. Reversed the order for the second 1080p pair. No lost trace
records. The candidate could skip a busy present during a world update.

| Resolution / speed | Control commits/s | Trial commits/s | Control return p95 ms | Trial return p95 ms |
|---|---:|---:|---:|---:|
| 1080p 2× | 60.0 | 60.0 / 60.1 | 8.69 | 15.10 / 14.10 |
| 1080p 3× | 60.0 / 60.9 | 67.0 / 70.0 | 8.77 / 8.74 | 16.45 / 15.15 |
| 4K 3× | 55.1 | 56.7 | 20.26 | 20.21 |

Excluded the first 2× control: first present at 31.775 s, auto-exit
capture pause due at 13.944 + 19 s, last commit at 32.964 s. Its
1.7 commits/s window covered mostly paused gameplay. The valid 2×
control and both 2× trials returned 119.7–119.9 presents/s.
At 4K neither member of the pair timed out. The 1080p 3× throughput
gain came with materially worse frame tails, including at normal speed.
Removed the timeout and its renderer API rather than ship that tradeoff.

The desktop returned to approximately 120 Hz during this experiment.
Do not compare the absolute rates below to the 59 Hz sweep as an A/B test.
At 1080p 2×, a 1 ms wait produced 703 successful returns and 725 rejected
attempts in seven seconds. With 4 ms per VSync wait the pilot recorded
839 successful returns and 199 busy attempts. At 3× it recorded 834 and
163 respectively. All busy attempts in these 4 ms trials used retained
pictures. The timeout occurs before acquiring an image; a busy attempt
is neither a native present nor an out-of-date swapchain.

At 4K 3× the same pilot recorded 57.3 commits/s and only one busy
attempt. Between commit and the next live enqueue, 400 of 401 samples
included a `pre_update` rejection for `frame_credit` (median commit to
enqueue 9.89 ms). For 1080p 3× this was 346 of 488 (6.03 ms).
These are observations of the reservation gate, not measurements of
individual GPU passes. CPU settlement alone cannot retire a GPU reservation.

## Matched overview, retiring superseded repeats

The resident continuation marks its ticket published after installing
the new solver epoch. Old offers can no longer begin another surface wait
between that point and main releasing the joint boundary. CPU gameplay
and Box2D still commit with the solver before the next tick.

Linux/Vulkan RTX 2080, `clang-rel`, same overview and trace protocol as
below. Twelve runs, zero lost trace records. The baseline rows in the next
section use the same camera. Counts are API returns, not scanout.

| Resolution | Mode | Speed | Returns/s | Return p95 ms | Boundaries/s | Commits/s |
|---|---|---:|---:|---:|---:|---:|
| 1080p | Follow VSync | 1× | 58.7 | 17.32 | 29.9 | 30.0 |
| 1080p | Follow VSync | 2× | 58.6 | 17.32 | 58.6 | 58.6 |
| 1080p | Follow VSync | 3× | 58.6 | 34.31 | 43.9 | 43.9 |
| 1080p | Paced 60 | 2× | 57.6 | 18.37 | 57.4 | 60.0 |
| 1080p | Uncapped | 2× | 160.4 / 157.9 | 15.46 / 15.52 | 58.4 / 60.0 | 59.9 / 60.1 |
| 1080p | Uncapped | 3× | 175.9 | 12.47 | 88.0 | 88.1 |
| 4K | Follow VSync | 1× | 58.6 | 17.30 | 30.0 | 30.0 |
| 4K | Follow VSync | 2× | 58.6 | 17.31 | 58.6 | 58.6 |
| 4K | Follow VSync | 3× | 58.6 | 17.32 | 58.6 | 58.6 |
| 4K | Uncapped | 3× | 145.1 | 14.66 | 72.6 | 72.6 |

At 1080p 2× Follow VSync the pilot changed 29.3 → 58.6 boundaries/s
at the same return rate. It rejected 777 stale claims for 410 accepted
claims. The second uncapped baseline produced 258.6 returns/s and 48.1
boundaries/s with a 6.68 ms return p95. Uncapped throughput and tail
latency remain worse even though the world changes more frequently.
The 3× selector does not guarantee 90 commits/s; the 1080p VSync sample
even delivered less game time than 2×. These results do not meet the
performance release gate.

## Matched overview, before retiring superseded repeats

Same Linux Release protocol and [1,8) second window as below. All 11
traces recorded the same initial camera `(170.67,170.67,-205.87)`, cut 2,
scale 1 and zero lost records. The desktop delivered about 59 returns/s
under VSync during this sweep, not the earlier 120.

| 1080p | Build | Returns/s | Return p95 ms | Boundaries/s | Boundary p95 ms | Commits/s |
|---|---|---:|---:|---:|---:|---:|
| Follow VSync | baseline | 58.6 | 34.28 | 14.7 | 83.16 | — |
| Follow VSync | pilot | 58.6 | 17.32 | 29.3 | 34.53 | 29.3 |
| Paced 60 | baseline | 58.9 | 17.72 | 26.7 | 51.68 | — |
| Paced 60 | pilot | 58.9 | 17.32 | 33.4 | 34.51 | 38.9 |
| Uncapped | baseline | 260.6 | 7.62 | 47.9 | 27.43 | — |
| Uncapped | pilot | 162.1 | 15.36 | 59.7 | 24.67 | 60.1 |

With Follow VSync, 1×/2×/3× achieved 29.1/29.3/29.3 commits/s at
1080p and 29.3/29.3/29.4 at 4K. In the 1080p 2× trace, frame 5055
selected retained boundary 52 at +2003.510 ms, main committed 53 at
+2003.529 ms, and the repeat returned at +2020.388 ms. The next live
claim occurred at +2023.700 ms.

The real-window exercise passed workshop return, brush surface, continuous
replay and quit after restoring the overview, recapturing the resumed
boundary and arming history before the next tick. Both baseline and pilot
missed six minimize/suspension/restore checks with zero iconify events.

## Preliminary display-owned pacing runs (different cameras)

**These runs cannot establish a performance regression or recovery.**
The first presented frame exposed a camera mismatch: the baseline used
the overview at `(170.67,170.67,-205.87)` and the pilot used the basin
close-up at `(86.67,36.67,-78.63)`. The close-up also placed the terrain
exercise's protected-cell pick next to the resizable tool window. Only
explicit `--repro-ticks` runs now request the close-up.

Linux/Vulkan, RTX 2080, `clang-rel`, Lighting Lab, 1920×1080. The table
compares `origin/main` (`aee26778`) with the one-slot pilot on `2aba0c0c`
before the final telemetry and provisioning corrections. Serial run order:
Follow VSync baseline then pilot, paced pilot then baseline, uncapped pilot
then baseline. Use `PPR_FRAME_TRACE=1`, `--width 1920 --height 1080
--worldgen-profile lighting_lab --display.pacing MODE --no-focus-throttle
--exit-after 19` and `--game-speed 2` on the pilot only.

Count `presentC/return/presented`, changes in presented boundary sequence,
and `simulation/commit/joint` separately in [1,8) seconds from the first
presented world picture. All six traces reported zero lost records. The
baseline lacks the joint commit event. API returns do not measure scanout.

| Mode | Build | Returns/s | Return p95 ms | Boundaries/s | Boundary p95 ms | Commits/s |
|---|---|---:|---:|---:|---:|---:|
| Follow VSync | baseline | 119.9 | 8.67 | 30.6 | 33.68 | — |
| Follow VSync | pilot | 115.9 | 20.30 | 57.7 | 23.03 | 57.7 |
| Paced 60 | baseline | 59.3 | 21.44 | 29.6 | 37.72 | — |
| Paced 60 | pilot | 59.3 | 20.45 | 39.7 | 34.67 | 51.1 |
| Uncapped | baseline | 195.0 | 9.66 | 42.9 | 29.78 | — |
| Uncapped | pilot | 116.0 | 20.36 | 58.0 | 23.08 | 58.0 |

The pilot removes simulation-dependent client delays and redraw budgets.
The earlier 25 ms fresh-to-retained delay is gone, but the reverse
transition remains uneven. Uncapped, 406 fresh-to-retained intervals had
a 0.18 ms median and 405 retained-to-fresh intervals had a 16.53 ms
median. No pilot claim was rejected as stale. Faster world updates did
not restore even display cadence; this comparison does not establish a
GPU cause or sustained 60 ticks/s.

After the provisioning and telemetry corrections, a serial Follow VSync
sweep used the same active window. Each entry is one run. No trace lost
records. The last 4K run changed to a 17.18 ms median return interval
from 8.13 ms at 2×; this is not a controlled comparison of solver cost.

| Resolution | Speed | Requested ticks/s | Commits/s | Returns/s | Return p95 ms |
|---|---:|---:|---:|---:|---:|
| 1920×1080 | 1× | 30 | 30.0 | 108.6 | 17.01 |
| 1920×1080 | 2× | 60 | 53.1 | 106.4 | 24.78 |
| 1920×1080 | 3× | 90 | 56.0 | 112.1 | 22.40 |
| 3840×2160 | 1× | 30 | 30.0 | 110.6 | 16.88 |
| 3840×2160 | 2× | 60 | 50.7 | 101.6 | 24.72 |
| 3840×2160 | 3× | 90 | 29.3 | 58.6 | 17.30 |

At 1080p 2×, paced returned 58.9 frames/s with 39.1 commits/s and
uncapped returned 141.1 frames/s with 60.0 commits/s. The latter is
one achieved window, not sustained throughput across display modes.

In a separate Nsight Systems Vulkan/NVTX capture of 1080p Follow VSync,
`frame_summary` reported a 17.22 ms median API return interval across
the capture. `graphics_api_summary` for frame 316 measured 16.771 ms
inside `vkAcquireNextImageKHR` in a 17.553 ms interval. This identifies
where that frame waited. Scheduling and concurrency facts were unavailable
(`SCHED_EVENTS` absent); the capture does not establish a GPU bottleneck
or explain the different cadences across runs.

## Earlier released-scene redraw pilot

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
