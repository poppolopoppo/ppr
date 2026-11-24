# PPR test-suite audit

I have what I need. No files were modified. Here is the audit.

---

# PPR test-suite audit — cost, value, and a target matrix

**Method (read-only).** Ground truth is the generated CTest registration in `out/build/clang-dev/**/CTestTestfile.cmake` (83 entries, exact filters/properties), `Testing/Temporary/CTestCostData.txt` (historical per-entry averages), and four recent matrix logs. Per-leaf costs come from harness output captured in `/tmp/opencode/{material-gpu,codec-gates}.log` and `Testing/Temporary/LastTest.log.tmp164f0`. No builds/tests were run.

## 1. The matrix is two matrices, not one

| | entries | what it is |
|---|---|---|
| Registered | **83** | everything below 5 targets: app 48, game 19, asset 14, core 1, sim 1 |
| **Routine** (`ctest --preset clang-dev`, `-LE gpu_validation`) | **37** | 23 gpu-locked + 14 CPU. Measured **1401–1441 s** |
| Opt-in (`--preset clang-dev-gpu`, `-L gpu_validation`) | **46** | 46 gpu-locked. Includes `matter_pressure_gpu` alone at ~797 s |

69 entries carry `RESOURCE_LOCK gpu`. The routine wall clock decomposes almost exactly as:

```
1401 s  =  1168 s  serialized gpu-lock chain  +  233 s  game.tests.worldgen_preview solo block
```

That is the whole budget. Everything else hides in the gaps.

### Routine-lane cost map (measured, s)

| entry | cost | lock |
|---|---|---|
| `app.world_lighting_settlement` | **551.8 – 586.5** | gpu;window |
| `game.tests.worldgen_preview` | **232.1 – 233.4** | — (PROCESSORS 4) |
| `game.tests` | 182.5 – 223.9 | — |
| `app.world_lighting_material` | **197.5 – 212.7** | gpu |
| `app.functional_cpu` | 120.8 – 145.6 | — |
| `engine.tests.sim` | 71.3 – 90.3 | — |
| `app.world_lighting_projection` | 64.5 – 65.9 | gpu |
| `app.services_cpu` | 65.0 – 65.3 | — |
| `game.tests.lighting_lab` | 52.5 – 56.7 | — |
| `app.world_lighting_scalar` | 49.7 – 50.1 | gpu |
| `asset.gpu_misc` / `gpu_grid_particles` / `gpu_picture` | 41 / 34.5 / 32 | gpu |
| `app.death_lifecycle` | 26.3 – 27.7 | gpu |
| `asset.spatial_grid_gpu` / `gpu_grid_surface` / `spatial_grading_gpu` | 23.8 / 21.4 / 9.3 | gpu |
| `app.slow_gates` / `world_lighting_codec` | 20.4 / 20.0 | gpu |
| `app.checkpoint_cpu` / `post_process` / `services_window` / `reconstruction` | 15 / 13.5 / 11.4 / 9 | mixed |
| `core` | **5.5 – 6.5, or 300 s on hang** | — |
| 12 more | ≤ 7.1 each | — |

**Settlement + material = 749 s = 53 % of the routine wall clock.** Those two entries are the matrix.

## 2. `engine.tests.core` 300 s timeout — deadlock, proven by the watchdog

Evidence chain:

- `final-regular.log:73–81` — **nine** consecutive reports, all the same leaf:
  `⏳ test stalled: core/channel/raw_channel/concurrent_mpsc elapsed=30.00s … 270.00s (timeout=30.00s)`, no `✅` line ever emitted, then CTest kills at 300.04 s.
- In the same process, immediately before it, `concurrent_spsc` (2.7 ms), `concurrent_mpmc` (24.2 ms) and `concurrent_close_wakeup` (50.8 ms) all passed. The leaf normally costs ~10–25 ms.
- Isolated rerun: `engine.tests.core` = **4.11 s** (`Testing/Temporary/LastTest.log`), i.e. the whole entry.
- Frequency: 1 hang in 3 recent `-j4` matrices (`final-regular` hangs; `p0b-regular2`, `p0b-regular3` pass).

**Verdict: a real deadlock, not a long test and not an ordering artefact.** A test that is merely slow emits intermittent reports *interleaved with completions* — which is exactly what settlement does (see §3). A constant leaf with zero completions for 270 s is stuck.

The blocking primitives in the leaf are all in `RawChannel`, and there is a concrete lock-inversion cycle:

- `Core.Concurrency.Channel.cpp:156–175` — `producerReserveAssumeNotClosed_` takes `m_producer_mutex` (`:163`) and, when the ring is full, **blocks in `m_read.wait(read_pos)` while still holding that mutex** (`:169`).
- `:211–217` — `producerSubmit` needs the *same* `m_producer_mutex` to clear `flag_busy` and advance commit.
- `:223–231` — the consumer returns to `m_commit.wait()` whenever `read == commit`.
- `advanceCommit_` (`:190–208`) deliberately stops at a `flag_busy` head, so `commit` cannot pass a reserved-but-not-submitted record.

Cycle, requiring ≥2 producers and a full ring:

1. Producer **A** reserves the head record → `flag_busy`, releases the mutex, then is preempted.
2. Producers **B/C/D** fill the ring; each submit cannot advance `commit` past A's busy head, so `commit == read`.
3. A producer needing space now holds `m_producer_mutex` and waits on `m_read`.
4. The consumer sees `read == commit` and waits on `m_commit`.
5. A now wants the mutex to submit; nobody can move `m_read` except the consumer; nobody can move `m_commit` except A.

`concurrent_mpsc` (4 producers × 500 msgs through a 4 KiB ring, `Core.Concurrency.Channel.Tests.cpp:370`) builds precisely this state; 2000 records through ~256 slots means the ring is saturated for the whole test. `concurrent_spsc` cannot hit it (single producer never blocks with a busy record outstanding); `concurrent_mpmc` (`:434`, 8 producers) is equally exposed and will hang eventually.

**This is an engine defect, not a test defect.** `Core.Logger.cpp:121` and `:155` call `producerReserve(..., wait_if_full)` for error-level records from any thread — the same cycle can wedge the logger in production. `concurrent_mpsc` is the only test that catches it: **keep it, and keep `concurrent_mpmc`.**

**Correct fix (in order):**
1. Do not block on `m_read` while holding `m_producer_mutex`. Release it, wait, re-lock, re-validate — the existing `yield_if_full` branch (`:170–173`) already does exactly this and is the template. Reservation stays safe because nothing is reserved until the full check passes under the lock.
2. Capture one `thread apply all bt` from a reproduced hang to confirm the cycle before/after; the watchdog names the leaf but not the frame.
3. Make the watchdog *fail*, not just print. Today `Core.UnitTest.cpp:141–190` only reports, so a deadlock costs the full CTest timeout **and silently discards every remaining core leaf** — that is why the matrix reported "1 failed" while all core coverage was lost for that run. An opt-in `--watchdog-abort` (e.g. fail after 2 consecutive reports with no completion, or `--watchdog-timeout 60 --watchdog-abort`) turns this into a named failure at ~60 s. **Do not raise the 300 s CTest timeout**; it is only the backstop.
4. Minor: `Core.UnitTest.cpp:161` prints `path.view()` after unlocking while the buffer is reused, which is why stall lines appear garbled (`…attempthesencode`, `…_until_accepted_resolveion`). Copy the path before unlocking.

**Does this explain other long entries? No — distinct flake.** Settlement (551–661 s) prints stalls for *every* editor leaf and each is followed by a `✅` at 27–100 s: genuinely long leaves. Material's 194 s matches its leaf sum exactly. `game.tests` 182 s vs 149.8 s leaf sum. `worldgen_preview` 233 s is one leaf. All real work. The watchdog output itself is the discriminator: *repeat-without-completion = hang; report-then-complete = slow.*

## 3. Highest-value finding: the routine lane skips the entire matter GPU gate

`gpu_validation` is overloaded. 46 entries carry the label; **only 14 actually set `PPR_TEST_GPU_VALIDATION=1`** (`app`: reconstruction, backend, codec, projection, scalar, material, settlement twins + `app.gpu_validation`; `asset`: 6). The other **32 are ordinary device tests** — every `matter_*_gpu` in app, and the game `matter_*`/`particle_tools`/`service_door` entries.

Because the routine preset excludes that label, `ctest --preset clang-dev` silently runs **none** of: `matter_fork_gpu`, `matter_contact_gpu`, `matter_material_gpu`, `matter_grid_gpu`, `matter_resident_gpu`, `matter_terrain_gpu`, `matter_schedule_gpu`, `matter_constitutive_gpu`, `matter_properties_gpu`, `matter_runtime_*`, nor any game matter gate. The `matter_fast` repeated-use gate is effectively `sim + checkpoint_cpu + publication_hold_cpu + matter_adapter` on this host. Meanwhile `clang-dev-gpu` re-runs 32 entries that don't need debug layers, so the one lane that *would* cover them is slow and badly targeted.

Not a time problem — a coverage problem, and directly relevant to the current particle/P0/P1 work.

**Fix:** split the label into `gpu_device` (needs the device, gets `RESOURCE_LOCK gpu`) and `gpu_validation` (debug-layer twin only, 14 entries). Then define lanes explicitly: routine = `-LE gpu_validation -LE matter_long`, delivery = `-LE gpu_validation`, validation = `-L gpu_validation`. Budget the matter_fast GPU shards (~12 entries, ~80 s serialized) into routine deliberately.

## 4. Where the wall clock actually goes

### 4.1 `app.world_lighting_settlement` — 552–661 s, 42 % of routine; 462 s of it is 11 editor leaves

Per-leaf (measured): `editor_review_focus…` **100.4**, `editor_reports_the_accepted_upsampling_state…` 57.9, `editor_inspection_stamp…` 44.1, `editor_scene_survives_a_rejected_resolve…` 43.0, `editor_mid_history_edits…` 42.1, `editor_world_activation_expires_a_held_publication` 40.6, then four `editor_ambiguous_*` leaves at 26.8–26.9 each plus `editor_stale_publication_epoch…` 26.9. The 11 non-editor leaves total 143.8 s.

Concrete, coverage-preserving merge: **the four `editor_ambiguous_{scene,resolve,present}` + `editor_armed_resolve_failure` leaves** are one fixture with a different injected failure point. Merging them into one leaf that walks the four injection sites sequentially pays the ~20 s window/editor/first-frames setup once instead of four times: **≈ −80 s** with every assertion retained. `editor_stale_publication_epoch` (26.9) is also a near-twin of the non-editor `stale_publication_epoch_is_rejected_before_encode` (20.3), but at a different fixture level — keep both.

Two outliers need measurement, not deletion: `editor_review_focus…` is 4× its peers at 100 s, and `held_publication_keeps_the_last_accepted_lighting_attempt` sometimes fails at `Settlement.Tests.cpp:403` (`buffer != nullptr`, i.e. the retained lighting buffer is null after a held publication) — it failed in `p0b-regular2` and passed both in isolation (504 s) and in `final-regular` (586 s). That is a real hold-path defect or contention, and it is unique coverage — **keep and fix**.

### 4.2 `app.world_lighting_material` — 194–213 s, 77 leaves: keep

Median leaf ~2 s; the distribution is broad and legitimate for the active particle-surface/unification work. One outlier: `particle_surface_packed_boundary_coverage` **37.6 s** (next is 10.8 s) — likely an oversized grid; reducing resolution while keeping the assertion is worth ~30 s. Six `particle_orientation_*` leaves (defined at `Material.Tests.cpp:3042–3575`) are **orphaned** and never run — see §5.

### 4.3 `world_lighting_scalar` — 50 s for two leaves; one is a measurement probe

`Scalar.Tests.cpp:2308` registers only `scalar_pilot_full_size_accepts_and_publishes` and `scalar_pilot_full_size_timing_probe`. The probe runs 250 full-size frames, then asserts only `m_milliseconds > 0` and internal grouped/total consistency (`:1958–1961`) and prints the histogram. It gates nothing. It is the exact analogue of the matter cost/correctness/precision entries, which are opt-in and outside `matter_fast`. **Move it to a `world_lighting_scalar_diagnostic` entry gated on the same opt-in switch: −40…45 s of serialized GPU time, zero assertion coverage lost.**

### 4.4 `game.tests.worldgen_preview` — a 233 s solo block for one property

`game/CMakeLists.txt:467–474` declares `PROCESSORS 4` and `TIMEOUT 600`. With `-j4`, that means the entry needs **all four** CTest slots, so it can never overlap the GPU chain: it always adds its full 233 s. It is two worldgen export/crop leaves in a single-threaded test runner. If it does not actually use four cores, `PROCESSORS 1` (or 2) lets it hide behind the 1168 s chain: **−233 s, one property, no coverage change** — the single cheapest large win in the suite. Measure core utilization first; if it genuinely saturates four cores, leave it alone.

### 4.5 Process startup is *not* the problem

Merging CTest entries buys far less than the premise suggests:

| entry | wall | sum of leaves | process/device startup |
|---|---|---|---|
| `world_lighting_codec` | 24.0 s | 20.5 s (25 leaves) | ~3.5 s |
| `world_lighting_backend` | 5.0 s | 3.7 s (7) | ~1.3 s |
| `world_lighting_material` | 194 s | 194 s (77) | ≈0 |
| `world_lighting_settlement` | 606 s | 606 s (22) | ≈0 |

The cost is **per leaf**, not per process: almost every leaf creates its own device, shader session and pipelines. Merging `backend + codec + negative_gates` into one entry saves ~2.6 s. And the app CMake comments (lines 148–155) record that a group-scoped shader/device owner was already measured and **rejected** for matter (a shared Slang session made program creation 10× slower). So: do not spend effort on entry merging for startup; consolidate *leaf fixtures* where one fixture can hold several sub-cases (settlement's ambiguous family).

## 5. Dead leaves and stale scaffolding (all cost ~0, all mislead)

`PPR_UNIT_TEST(name)` only defines `inline constexpr auto name` (`lib/engine/tests/include/pP/UnitTest.h:7–9`); a leaf runs only if a group's `run.recurse({...})` lists it. These are defined and never registered anywhere:

| file | orphaned leaves | disposition |
|---|---|---|
| `App.WorldLighting.Scalar.Tests.cpp` | **14** — `schedule_visits…`, `counter_exhaustion…`, `source_buffer_contracts…`, `source_and_transport_numeric_status…`, `cascade_storage…`, `terminal_sky…`, `terminal_traces…`, `source_reports_emission…`, `source_metal…`, `source_hot_opaque…`, `intrinsic_source…`, `cascade_lower_levels…`, `cascade_retains…`, `reflected_cascade_bindings…` | **delete the 5 RC-path ones** (`cascade_storage`, `cascade_lower_levels`, `cascade_retains`, `terminal_sky`, `reflected_cascade_bindings`): all read `pass.cascadeIntervalsForTest()`, which the registered leaf asserts is `nullptr` — the RC interval buffer is gone (`Scalar.Tests.cpp:1791`). **Decide the other 9**: they describe current HRC scalar transport (source emission, metal/receive-only, terminal trace, admission, numeric status) and would be worth re-registering at ~2.5 s each if they still pass. Do not leave them as implied coverage. |
| `App.WorldLighting.Material.Tests.cpp` | 6 `particle_orientation_*` (`:3042–3575`) | same question — GONE if the orientation publication path is dead, re-register if live |
| `Asset.Render.Gates.Tests.cpp` | `grid_terrain_words_initialize_reset_and_republish_after_device_loss`, `grid_source_palette_uses_filtered_texture_mean` | delete the leaves **and** their two tokens from `ppr_asset_gpu_misc_filter` (asset `CMakeLists.txt:135,146`) — the tokens select nothing today |
| `App.GridPass.Tests.cpp` | `grid_staged_visual_accepts_a_translucent_particle_form` | review |
| `Core.Config.Cli.Tests.cpp` | `exit_code_constant` | delete |
| `game/colony/Content.Tests.cpp`, `game/ui/Game.UI.Tests.cpp` | 1 each | review |

A filter token that matches nothing is silent (prefix matching in `Core.UnitTest.cpp`), so these never announce themselves.

The earlier RC removal already paid off: `world_lighting_{cascade,fine,trace}` + their validation twins + a 60 s timing probe are gone from the registration, ~330 s of serialized GPU time removed. What remains is the orphaned source and one stale probe (§4.3).

## 6. Keep — do not touch

- **`engine.tests.core`** — 4–6 s, the only place the suite exercises channels, scheduling, contexts, allocators, I/O. Fix the deadlock; never delete or split it.
- **`concurrent_mpsc` / `concurrent_mpmc`** — the only tests that catch the §2 deadlock.
- **`frame_stages`** (`RUN_SERIAL`, 0.5 s, 200 ms pacing bound), **`frame_fence`**, **`death_lifecycle`**, **`slow_gates`**, **`display_window`** — timing/teardown gates; cheap and unique.
- **`world_lighting_settlement` non-editor leaves**, **`world_lighting_material` particle-surface family** — current production paths under active work.
- **`engine.tests.sim`** (71–90 s) and **`game.tests.checkpoint_cpu` / `publication_hold_cpu`** — the `matter_fast` CPU half.
- **`asset.gpu_*` correctness shards** — 7–41 s each, real device pipelines.

## 7. Prioritized actions

| # | action | exact target | expected saving | coverage | risk |
|---|---|---|---|---|---|
| 1 | Fix `RawChannel` full-ring deadlock; add fail-fast watchdog abort | `Core.Concurrency.Channel.cpp:169`; `Core.UnitTest.cpp` | eliminates a 300 s hit and the loss of all core coverage; core stays 5 s | none lost | low, but needs one gdb confirmation |
| 2 | `worldgen_preview` → `PROCESSORS 1`/2 (verify it isn't 4-thread) | `game/CMakeLists.txt:471` | **−233 s wall** | none | low |
| 3 | Merge the 4 `editor_ambiguous_*`/`editor_armed_*` leaves into one fixture | `App.WorldLighting.Settlement.Tests.cpp:1766–1904` | **−80 s** | all assertions retained | low |
| 4 | Make `scalar_pilot_full_size_timing_probe` opt-in | `App.WorldLighting.Scalar.Tests.cpp:1866`, group `:2308` | **−40…45 s** | probe still available on demand | none |
| 5 | Split `gpu_device` from `gpu_validation`; put the matter_fast GPU shards in routine | `cmake/Tests.cmake` call sites + presets | **+~80 s** cost, but restores the matter gate | **gains** the largest coverage hole | low |
| 6 | Delete 5 RC cascade leaves + 3 other orphans + 2 dead filter tokens; decide the 9 HRC orphans | §5 files | ~0 s, less dead source | none (they never ran) | low |
| 7 | Investigate `editor_review_focus` (100 s), `particle_surface_packed_boundary_coverage` (37.6 s), settlement `buffer != nullptr` flake | Settlement `:2132`, Material `:9968`, Settlement `:403` | potentially −100 s | none if fixed not trimmed | medium |
| 8 | Collapse the five zero-cost `matter_*_diagnostic` entries into one | app `CMakeLists.txt:218–234, 307–355` | ~2 s, 4 fewer slots | none | low |
| 9 | Optional delete: `world_lighting_hrc_negative_gates` (`WILL_FAIL`, rejected codecs) | app `CMakeLists.txt:806–815` | −3.7 s | expected-failure control only | low value, but `WILL_FAIL` also masks crashes — I'd delete |

### Target matrix

```
today                                      1401 s  (23.4 min)
  − worldgen_preview solo block  (#2)      −233
  − settlement ambiguous merge   (#3)       −80
  − scalar timing probe to opt-in (#4)      −45
  − negative gates               (#9)        −4
  = ~1039 s  (17.3 min)   with zero coverage loss
  + matter_fast GPU shards       (#5)       +80   →  ~1119 s (18.6 min), coverage restored
```

**~10 minutes is not reachable by merging or deleting startup overhead**, because 83 % of the routine clock is a correctly serialized device chain and the remaining big items (settlement 400 s after the merge, material 194 s, asset shards ~165 s) are real GPU pixel/timing work with unique assertions. Two honest ways to approach 10 min, both of which need your decision:

1. **Two-way device concurrency for correctness-only entries** (settlement + material are pixel/value assertions, not timing gates). Split `gpu` into `gpu_timed` (frame_stages, frame_fence, death_lifecycle, slow_gates, display_window, timing probes) and `gpu_bulk` assigned round-robin across two lock names so two bulk entries share the device. ~970 s of bulk work over two workers ≈ 550–650 s with contention ≈ **11–12 min**. Risk: contention changes the measured values in a few absolute-position/quantization leaves and lengthens the 30 s watchdog noise; must be validated against the timing-gate list before adoption.
2. **Accept ~17 min routine + a separate 20 min delivery lane.** Given the routine lane currently doesn't run matter at all, this is arguably the more honest split.

My recommendation: do #1 and #2 immediately (they are pure wins and #1 is a production bug), then #3/#4, then #5 to restore matter coverage, and treat two-way device concurrency as a measured experiment rather than a blanket change.
