# Live session pacing — 2026-12-14

## Uncapped frame pairing investigation

Nsight Systems, 1080p Lighting Lab overview, 2× uncapped, three seconds
starting 13 seconds after launch. `frame_summary` found alternating
`vkQueuePresentKHR` return intervals (even median 16.029 ms, odd
median 0.206 ms, overall p95 17.771 ms). In the 19.55 ms frame 210,
`graphics_api_summary` showed 0.329 ms total for the top Vulkan CPU
API, `vkUpdateDescriptorSets`. `thread_scheduling` reported 8.759 ms
blocked for RenderLane. `thread_concurrency` found at most three
concurrent threads. `callstack_summary` had no blocked stacks and
18/19 samples with broken backtraces; `frame_scan` had no ETW data.
This confirms pairing but does not identify a particular blocking call.

Separate Release traces added an admission event at the transition
into pending physics. Compare admission of the next resident tick with
the first render claim for the committed boundary in [1,14) seconds.
At 2×, all 774 matched samples admitted the next tick before the claim;
772 were followed by a retained picture, median gap 0.14 ms. At 3×
all 802 admitted before claim, versus only one of 391 at 1×.

A diagnostic trial gave the first picture up to 12 ms after release
before admitting another tick, ending the delay on successful return.
Using [1,8) seconds, two 2× runs reduced return p95 to 10.75 and
11.78 ms, but only achieved 38.9 and 35.4 ticks/s. In the first,
every one of 273 displayed boundaries incurred two fresh renders.
Reject waiting for presentation: it transfers the stall to gameplay.

Ending that delay at enqueue instead of return exposed a different
failure. The main thread could seal the next tick before the queued
frame claimed its live permit (`writer_sealed`). The two 2× runs reached
60.0 and 59.9 commits/s but only 17.7 and 18.1 distinct presentations/s;
3× reached 79.9 commits/s but only 2.6 distinct presentations/s. Reject
this approach. The first cold control only had 2.5 seconds of active
ticks and is excluded.

To isolate the duplicate-render cost, the return-wait trial reused the
picture for a second request for the same in-flight boundary. At 2×
this reached 200.0 returns/s and 11.87 ms p95, versus 119.1 and 18.50 ms
for the interleaved original-order control. Commits fell from 59.9 to
50.3/s. The trade is unacceptable. These are diagnostic runs with
different GPU load (mean warm HRC 6.85 vs 6.11 ms), not release claims.

With the same duplicate suppression and 500 µs retirement checks, 2×
returned 226.3/218.3 pictures/s (p95 10.56/10.65 ms), but committed
56.7/54.9 ticks/s against the original-order control's 60.0. At 3×
it committed only 55.0 ticks/s. The 2 ms comparison had only 2.9 s
of active ticks, so it cannot isolate the polling contribution.
Removed the experimental wait, reuse policy, admission trace and timer.

## Session owner extraction — Release checks

### Ownership handoff

`ad0c6b47` reduced direct application fields from 171 to 16. The
lifetime/dispatch review passed, but the application still contains
about 131 methods. The following acceptance criteria track decisions,
not member counts. Items marked open remain architectural work.

| Owner | Decision and interface | Observable check and open work |
|---|---|---|
| `GameSession` | Active/retiring driver lifetime via `publish`, `restore`, `shutdownActive`; delivery ordering via `dispatch` | Empty delivery turn and retained-write tests; open: service and resume sequencing in `serviceSimulation` |
| `WorldSession` | Replacement and restoration via `beginReplacement`, `restoreFacts`, `queueCommand`, `takeResult` | Frontier/Hollows reload, cancellation and upload retry; open: candidate progression in `advanceWorldJob_` and workshop transitions |
| `SimulationController` | Wall credit, pause, step and selected speed via `admit`, `select`, `schedule`; debt priority via `canYieldToScene` | Injected-clock debt and 30/60/90 tick checks, measured achieved rates; sustained 90 unproven |
| `GamePresentation` | Staging, pose history, snapshot permit and redraw eligibility via `stageScene`, `take`, `stageOverlap`, `settle` | Stale epoch, dropped frame, exact capture, world change, pan and commit-to-return traces; open: host still interprets refresh and settlement flags |
| `GameTools` | Input ownership and inspection via `applyControlInput`, `pickAgent`, `refreshSelection` | Selection, terrain exercise and gesture checks; open: build validation, gesture refusal, terrain and panel decisions in the host |
| `GameDiagnostics` | Observations, latency correlation and SDK completion via `observeFrame`, `GameTelemetry`, `pollProfileSdkOperation` | First-return and independent fence tests; open: screenshot and profile orchestration in the host, live Details check |
| `GameAutomation` | Acceptance progression via `WorldAcceptance::advance`, exercise capture via `settleExerciseCapture` | Seed 42 acceptance and display exercise; open: display action and replay decisions in the host |
| `GameApplication` | Framework lifetime, composition, clock, window and external service dispatch | Startup, teardown and regression checks. Open until subsystem policy above leaves the host; `update`, `advanceWorldJob_`, `drawPanel_` are the largest mixed callbacks. |

### Runtime checks

The first extraction yielded on any pending runtime request, even with
an empty delivery batch. This prevented the world coordinator from
collecting a ready request. Frontier never reached phase 1; the control
completed in 23.8 s. `GameSession::dispatch` now reports a yield only
after applying a delivery. `empty_delivery_turn_allows_ready_runtime_collection`
exercises both turns with an inline runtime drain.

Format Fix, Check, semantic style, `clang-rel` build and seven focused
CTest entries passed. The first corrected Frontier run reached phase 4
and failed allocating the HRC interval pyramid (Slang out of memory).
With 4,580 MiB free before launch, the same binary passed Frontier and
Hollows, seed 42. Each reported peak retained atlases 2 and texture
entries 356. Display exercise returned 3: 100 passed, zero failed,
two incomplete. Both minimize and restore transitions completed, but
`minimized_suspension_1` and `_2` observed presentation advancement.

Both observations retained positive framebuffer dimensions (1024×768)
for the entire iconified window sample on X11. The presented frame
advanced from 15324 to 15342 and 15345 to 15360 in the respective
600 ms checks. `makeFramePacket` copied the positive extent verbatim,
so `hasRenderTarget` kept the presentation clock and submission active.
The correction maps iconification to a zero target extent in the owned
packet, preserving native window metadata for restore.

Verification (`minimize59`, Release Vulkan, RTX 2080, Lighting Lab
seed 42): Format Fix, Check, touched-file semantic style, build,
seven focused CTest entries and `--exercise-display` all exited 0.
All 102 cases passed. With native framebuffer still 1024×768,
the two 600 ms waits held frames 17112 and 17134 respectively.
Restore advanced to frames 17134 and 17159. The packet snapshot test
also checks that iconification and restore cannot mutate older packets.

Post-extraction Lighting Lab overview, `clang-rel`, 1920×1080 at
(300,120), uncapped without VSync, [1,8) seconds from first return.
ABBA with `origin/main` at `aee26778` and the working tree at `f8824f19`
plus the owner extraction. All four runs had visible X11 samples and
zero dropped trace events. Rates measure host returns, not scanout.

| Run | Returns/s | p50/p95/p99 ms | Fresh/retained | Distinct/s | Joint commits/s |
|---|---:|---|---|---:|---:|
| Main A | 186.3 | 4.71/10.49/11.20 | 402/902 | 43.7 | unavailable |
| 2× B | 115.4 | 0.98/19.12/20.99 | 404/404 | 57.7 | 57.7 |
| 2× B | 116.6 | 0.67/18.93/21.42 | 408/408 | 58.3 | 58.3 |
| Main A | 196.4 | 4.55/9.48/11.00 | 430/945 | 44.0 | unavailable |

All 812 local fresh→retained pairs returned less than 1 ms apart
(median 0.151/0.142 ms), versus zero of 612 on main (4.227/4.245 ms).
All 812 commits matched a first return. Commit→return mean 11.32/11.56 ms,
p95 14.22/14.12 ms; mean commit→enqueue 8.97/9.30 ms and acquisition
0.02/0.03 ms. Mean fence bounds 12.21–14.84/12.31–14.76 ms.
The presentation regression remains a release blocker. This comparison
measures the branch against main, not the incremental cost of extraction.

### Moving camera and frame credit

The full-tick reservation trial withheld a second client frame while
physics was pending without a staged scene. It reduced commit→enqueue
to 0.38/0.34 ms but delivered only 93.6/115.9 returns/s, p95 19.25/14.09 ms
in the [1,8) window. The interleaved control stopped committing at 6.9 s;
exclude it from paired comparisons.

In the 1080p uncapped zoomed vertical pan, the unmodified owner build
and main both maintained camera movement for seven seconds at the same
depth (−68.9463). The owner build showed 840 different successive poses
(420 live, 420 released redraws, zero retained) for 420 joint commits.
Main showed 1,241 successive poses. Return p95 was 16.57 vs 9.40 ms.
On the owner build the median gap within a boundary was 0.96 ms and
across boundaries 16.12 ms, vs 5.58 and 7.22 ms on main. Pairing persists
when the second frame redraws the scene for a changed camera. In the
earlier unzoomed pan the camera stopped partway through one run; exclude
the stationary tail from motion comparisons.

The narrower trial deferred the second request only until CPU settlement
of the first. The first cold trial did not begin presenting until 31.08 s;
discard its motion window. Start movement after the grid shaders load.
In a slower run the trial/control showed 77.0/76.6 different positions/s,
21.50/21.01 ms p95 and 54.3/53.1 commits/s. In the common [15,21) s
window, 184 trial redraws were obsolete at claim and one at enqueue,
compared to 184 total stale requests on the control. The wheel input
landed at different depths (−119.14 vs −99.28), so these figures do
not isolate the cost of the gate. There is no demonstrated gain.

Nsight Systems Vulkan batch captures (2 s starting 12 s after launch)
contained 741/417 `vkQueueSubmit` workload records on main/local.
451/250 had a duration of exactly 1 ns. Local first presented at 12.17 s
vs 6.68 s on main. These are not matched steady-state GPU stage timings;
do not use them to attribute a stall to a specific pass.

An uncapped trial yielded tick admission for up to 12 ms while a staged
scene or queued frame awaited pickup. Both 2× runs reached 163 returns/s
(9.06/9.19 ms p95), versus 125/s (17.09 ms) on the interleaved owner
control. Both committed only 41 ticks/s versus 60 on the control.
In each trial 282 of 287 distinct boundaries rendered twice, compared
with 10 of 418 on the control. This is a queue occupancy hint, not a
claim acknowledgment. Exclude the trial from production.

`--worldgen-report` recorded 1,324 owner and 348 queue-hint solver
samples, valid with no queries skipped. Mean GPU duration over each run
was 6.024/6.226 ms per tick, including 4.917/5.099 ms in fused stages.
In the final 60 samples, GPU durations were 5.465/6.694 ms and host
submit→ready observations 6.979/16.907 ms. Host observations include
queueing and delayed polling. Both final records had 12,288 particles,
eight substeps and five iterations. The trial started presenting at
33.50 s versus 6.51 s for the owner; these are diagnostic windows.
The cached main Release build uses `PPR_LOGGING_LEVEL=WARNING` versus
`INFO` locally. Its emphasis-level GPU summaries were compiled out.

Suppressing the second scene encoding during the bounded queue-hint
trial gave 235.0 returns/s and 9.96 ms p95 vs 127.9 and 17.15 ms for
the interleaved owner control in [1,8) s. All 414 commits had a
matching first return (mean 2.30 ms); 59.1 vs 60.0 commits/s.
The first trial stopped committing at 6.4 s, so exclude its [1,8)
summary. Over [1,14) s in the warm trial, return/camera capture p95
was 9.84/10.42 ms, distinct changes and commits both 59.5/s. Two
bursts per tick remain. In the first five measured seconds all 588
live enqueues across the two trials used the commit's client turn.

With vertical movement at verified depth −68.9463 the reuse trial
returned 169.9 different positions/s at 9.47 ms p95 vs 120.7 at
16.48 ms on the owner control. It committed 56.6 vs 60.0 ticks/s.
117 requests had no compatible picture. Main never received input
because its build omitted the shader startup log used by this script.
At 3× stationary the trial gave 258.1 returns/s at 8.72 ms p95 but
only 64.7 commits/s vs 83.4 on the control. At 1× it achieved 30.0
commits/s. Reject the 12 ms rule.

The next trial offers only the commit turn and, if already captured,
one immediately adjacent queued turn. Full two-tick debt takes priority.
Over [1,14) s two owner trials delivered 202.8/218.8 returns/s, p95
9.02/8.94 ms, 60.0 commits/s and 60.0/59.9 distinct changes/s. The
owner control delivered 138.2/s, p95 16.54 ms, 60.0 commits/s and
58.8 distinct changes/s. The control window moved during startup.
The 3× trial committed 76.1/s. The moving trial stopped panning partway
through; in the common [9.4,11.4) s after launch every return changed
pose (depth −68.9463). Trial/control: 143.5/131.0 positions/s,
16.08/16.15 ms p95, 59.5/60.0 commits/s. This brief interval does
not demonstrate a recovery of moving-camera p95.

### Logging-matched Release comparison

Separate `clang-rel` tree with `PPR_LOGGING_LEVEL=WARNING`, debug info
on, `-O3 -DNDEBUG` like the main binary. Same 1080p uncapped workload,
turn-limited trial, ABBA, [1,8) s from first return.

| Run | Returns/s | p50/p95/p99 ms | Fresh/retained | Distinct/s | Joint commits/s |
|---|---:|---|---|---:|---:|
| Main A | 245.9 | 4.34/8.16/8.64 | 482/1239 | 43.4 | unavailable |
| Trial B | 239.9 | 4.40/8.85/9.92 | 420/1259 | 60.1 | 60.0 |
| Trial B | 232.3 | 4.38/8.89/9.14 | 422/1204 | 60.1 | 60.0 |
| Main A | 245.9 | 4.33/8.13/8.59 | 481/1240 | 43.4 | unavailable |

All 840 commits matched; mean commit→return was 2.21/2.22 ms. Across
[1,14) s, estimated wait to the next return for uniformly timed arrivals
(`sum(gap²)/(2 sum(gap))`) was 4.09/4.03 vs 2.63/2.64 ms on main.
This measures clustering, not input latency or physical display time.

Vertical pan at depth −68.9463: trial 149.0/145.3 returns/s at
16.13/16.19 ms p95, 60.0 commits/s. Focused main 194.6 at 8.89 ms;
the first main run was unfocused. In 7 s starting 900 ms after crossing
the zoom threshold, 45 duplicate live claims followed a skipped iteration
between release and first capture and 36 followed a gap between captures.
In both cases the one-iteration overlap test missed the second capture.
Of 834 first returns, 524 were both denied credit on the commit turn
and subsequently claimed under a sealed writer.

Of the first returns under a sealed writer, 218/233 per run followed
gaps over 12 ms. Mean gap components in ms, using the same frame's
camera and claim events:

| Run | Previous return → camera | Camera → claim | Claim → return | Total |
|---|---:|---:|---:|---:|
| B1 | 10.80 | 3.01 | 1.77 | 15.59 |
| B2 | 10.48 | 2.73 | 2.14 | 15.35 |

These are host events. They locate the largest delay before the
camera sample without assigning it to a particular GPU pass.
Replacing picture-only overlap with held-scene redraw removed the
unavailable-picture requests in two unfocused pan samples, but p95
remained 16.14/16.09 ms versus 16.13 ms with picture-only overlap.

### Redraw keyed to the captured release

The next trial bound the second offer to the same released boundary
even across denied client turns. Scheduling still yielded only the
release turn and one queued overlap. All three pans were unfocused,
with throttling disabled, depth −68.9463, at least 94 different poses
per half second, no stale poses and no trace loss. In the 7 s window
starting 900 ms after crossing the zoom threshold:

| Run | Poses/s | Pose p95/p99 ms | Camera p95 ms | Distinct boundaries | Joint commits |
|---|---:|---|---:|---:|---:|
| Trial | 237.6 | 8.95/9.40 | 8.75 | 420 | 420 |
| Main | 197.0 | 8.80/9.81 | 9.10 | 324 | unavailable |
| Trial | 228.4 | 9.05/11.03 | 8.96 | 421 | 420 |

Mean commit→return was 2.59/3.21 ms for 419/420 in-window matches,
with exactly 420 live renders in each trial. The stationary comparison
still failed: 160.4 vs 219.6 returns/s, p95 16.98 vs 8.66 ms over
[1,8) s. Over [1,14) s 281 fresh returns were claimed under a sealed
writer. 1× achieved 30.0 commits/s, 2× 60.0, 3× 68.8 versus 68.5
for the INFO owner control. These are separate workloads; the pan
improvement does not clear the stationary regression.

### Half-interval credit trial

Let a release survive denied turns until 1.5 ticks of accumulated
credit. In two 1080p stationary runs this still produced 170.6/157.4
returns/s at 16.53/17.39 ms p95 vs main 234.3 at 8.55 ms. In trial
two, seconds [3,7) contained 127/117/124/118 returns with 53/59/58/59
fresh frames claimed under the next writer. Mean lighting GPU time
was 5.34–5.47 ms in those seconds vs 6.17–6.52 ms during [9,14)
when the same run reached 235–240 returns/s with no sealed fresh
claims. Lighting time alone does not explain the two regimes.

Pan: 161.9 poses/s at 16.10 ms p95 vs 186.3 at 9.30 ms, different
focus states. Follow VSync: 119.9 returns/s at 8.76 ms p95, Paced 120:
101.4 at 18.53 ms; both 60.0 commits/s. Uncapped 3840×2160 window:
117.0 at 18.68 ms and 58.6 commits/s. Uncapped 1080p 3×: 73.4
commits/s. The compact panel opened, but the Details click did not
switch modes. No trace loss in the stationary or display runs. Both
Release builds and seven focused tests passed. Reject this threshold.

### Full carry interval — rejected

The same eligibility window extended to `nextTickDelay + wallPeriod`
lost simulation throughput too. In 1080p ABBA, main returned 208.0/211.9
frames/s (8.98/8.87 ms p95), trial 134.3/144.0 (18.50/18.27 ms p95)
at 57.1/57.9 commits/s. At 3× the trial achieved 65.9 vs 64.4 commits/s
for the INFO owner control. In focused pans the trial delivered
126.4/129.4 positions/s at 17.03/16.85 ms p95 vs 162.6 at 10.84 ms
on main. The two runs included 291/269 consecutive sealed-to-sealed
first-return intervals averaging 17.42/17.36 ms. End the wait-for-credit
experiment. Format, semantic style, both builds and focused tests passed.

In a separate Paced 120 run, F3 → Details showed 60 matched ticks,
8.83 ms mean and 12.64 ms p95 commit to return. Pausing showed
`No matched ticks` while surface fences continued to update. The
live font rendered the range separator as `?` (`7.14?9.25 ms`);
use `to` for the fence range.

### Single-release coalescing pilot

Yield only on the release turn and one adjacent queued turn. If the
next writer has already started, use the renderer's redraw permit for
the preceding release when the snapshot has no terrain work. Older
backing needs the current snapshot. The tick schedule does not wait
for frame credit. INFO vs INFO owner control, 1080p uncapped:

| Workload | Returns/s | p95 ms | Commits/s | Distinct/s |
|---|---:|---:|---:|---:|
| Trial 2× stationary | 183.9 | 9.99 | 59.7 | 54.9 |
| Owner 2× stationary | 124.4 | 17.96 | 60.1 | 59.9 |
| Trial 3× stationary | 170.7 | 12.70 | 81.1 | 40.3 |
| Trial 2× pan | 187.4 | 10.78 | 59.9 | 48.1 |
| Owner 2× pan | 121.4 | 16.32 | 60.0 | 59.7 |

The control window moved during startup and pan focus differed.
The pan window began 900 ms after crossing the zoom threshold.
Trial vs control: 187.3 vs 121.3 distinct poses/s, 336 vs 417
in-window first matches at 2.70 vs 10.19 ms mean. Fewer rendered
world samples mean more intervening commits have no latency sample.
This pilot alone cannot establish parity with main.

### Coalescing across display modes — rejected

Matched WARNING Release ABBA, [1,8) s, 1080p stationary, no trace loss:

| Run | Returns/s | p95/p99 ms | Distinct/s | Commits/s |
|---|---:|---|---:|---:|
| Main | 238.4 | 8.25/8.73 | 44.6 | unavailable |
| Trial | 179.6 | 9.09/10.02 | 58.7 | 60.0 |
| Trial | 191.6 | 9.46/11.19 | 56.3 | 59.9 |
| Main | 231.3 | 8.54/9.03 | 43.9 | unavailable |

Last main window moved at startup. Trial: 389/284 live claims rejected
as writer sealed, 411/394 first returns (2.33/2.34 ms mean). Pan:
199.0/196.9 poses/s at 9.16/9.53 ms p95. Exclude the main pan:
after a focus change the last nine half-second bins had zero new poses.

Follow VSync returned 119.7/s at 8.71 ms p95, but coalescing reduced
world updates to 30.1/s at 60 commits/s. Paced 120 returned 97.7/s
at 16.94 ms p95 and 39.1 updates/s. The paced runs need the ordinary
snapshot path. Uncapped 1×/3× achieved 30.0/80.4 commits/s; 4K 2×
achieved 58.7 commits/s at 159.1 returns/s and 10.71 ms p95.
Details showed `5.45 to 7.91 ms` with the corrected range separator.
Both builds, formatting, style and seven focused tests passed.

### Uncapped-only coalescing with read-only overlap

Follow VSync restored 59.9 distinct world changes/s at 119.7 returns/s
(8.80 ms p95), 60 commits/s. Paced 120 measured 109.1/s at 16.65 ms
p95 vs main 118.7/s at 10.47 ms. During [1,8) s the trial dropped
53 released redraws at claim with stale boundary and writer sealed.
For example frame 2417 offered release 155 at 10783.111 ms, then
failed claim at 10783.460 ms. No deadline or credit change here.

In the matched uncapped 1080p ABBA, [1,14) s:

| Run | Returns/s | p95 ms | Expected wait ms | Distinct/s |
|---|---:|---:|---:|---:|
| Main | 237.9 | 8.30 | 2.74 | 43.2 |
| Trial | 238.0 | 9.88 | 4.10 | 59.8 |
| Trial | 209.8 | 9.97 | 3.75 | 58.5 |
| Main | 216.4 | 8.75 | 3.02 | 45.5 |

The first main window moved at startup. The trial sustained 59.9/60.0
commits/s. Read-only overlap reduced writer-sealed claim rejections
to 0/4 over [1,8) s, but still produced paired returns. The matching
focused pan gave 183.4 vs 177.3 poses/s, p95 11.20 vs 9.17 ms.
Second trial pan unfocused (173.6/s, 11.68 ms). Formatting, semantic
style, both builds and seven focused tests passed. Pacing gate open.

### Render-lane retry ordering — rejected

Servicing a frame wake before retrying an already pending operation
reduced Paced 120 stale redraw claims to 34/29 in the two seven-second
windows. Still only 111.1/113.1 returns/s, p95 14.74/13.66 ms vs main
118.6/s and 10.31 ms. Follow VSync regressed to 77.3/s at 24.28 ms
p95, 51.0 commits/s and 347 stale redraw claims. Reverted the change
to `runLane_`. The next check isolates admission of renderer-owned
backing between solver publication and joint release. The packed
particle identity, slab, lighting and actor resources belong to the
released scene, independently of live solver views.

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
