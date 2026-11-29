# PPR test-suite cleanup plan

# Test-suite cleanup & cost guidance (for the audit lane)

Read-only. Grounded in the current tree's generated registration (`out/build/clang-dev/**/CTestTestfile.cmake`, 83 entries), `Testing/Temporary/CTestCostData.txt`, the matrix logs in `Testing/Temporary/LastTest.log.tmp*`, and `/tmp/opencode/{material-gpu,codec-gates}.log`. Per-leaf numbers below are measured; estimates are marked.

## Verdict up front

The audit's diagnosis (per-leaf device/program work dominates; entry merging is worth seconds) is confirmed and strengthened. **One audit recommendation does not survive contact with the code: the 4-leaf settlement "ambiguous family" merge.** The quarantine latches admission until teardown (`App.Renderer.cpp:705-715`), so four scenarios cannot share one app instance; a merged leaf still pays four boots. The audit's −80 s is therefore not established. The honest no-coverage-change target is **≈18.6 min** (or **≈20.9 min** once the missing matter gate is restored); **17–18 min is reachable only by relocating the settlement editor family to the delivery lane** (recommended, keep one smoke leaf) or by a merged fixture that the tree's own prior measurement (`lib/engine/tests/app/CMakeLists.txt:148-155`: a shared Slang session made program creation 10× slower) makes unlikely.

---

## 1. Cost map: device work vs process/leaf startup

### 1.1 The routine lane is one serialized device chain plus one exclusive block

```
1401 s = 1168 s gpu-lock chain + 233 s game.tests.worldgen_preview (PROCESSORS 4)
```

Everything not `RESOURCE_LOCK gpu` hides in the 4 CTest slots (32-core host, `-j4`). Do not optimize CPU entries; they are off the critical path.

### 1.2 Per-entry decomposition (measured; wall vs leaf sum)

| entry | wall | leaf sum | process/first-device startup | verdict |
|---|---|---|---|---|
| `world_lighting_settlement` | 606.3 | 606.3 (22) | ≈0 | 42 % of routine; 462 s is 11 editor leaves |
| `world_lighting_material` | 194.1 | 194.1 (77) | ≈0 | median leaf 1.46 s; one 37.6 s outlier |
| `world_lighting_projection` | 65 | 28.5 (20) in an RC-era log; re-measure | ~2-3 | value + device mix |
| `world_lighting_scalar` | 49.7 | ~5 + ~45 | ~0 | 2 leaves; one is a 250-frame probe |
| `asset.gpu_misc` / `gpu_grid_particles` / `gpu_picture` | 41 / 34.5 / 32 | not in supplied logs | — | real pipelines; `SharedGpu` already shares the device |
| `world_lighting_codec` | 20.0-24.0 | 20.5 (25) | **3.5** | startup is 15 % |
| `world_lighting_backend` | 5.0 | 3.7 (7) | **1.3** | startup is 26 % |
| `world_lighting_hrc_negative_gates` | 3.7 | 3.7 | ≈0 | `WILL_FAIL` entry, see §3 |
| `game.tests.worldgen_preview` | 231.6 | 231.6 (2) | ≈0 | 56.5 + 175.0, one slot-exclusive block |

### 1.3 Settlement per leaf (the whole budget, measured)

| leaf | s |
|---|---|
| `editor_review_focus_keeps_old_screen_role_until_accepted_resolve` | 100.42 |
| `editor_reports_the_accepted_upsampling_state_across_switches` | 57.90 |
| `editor_inspection_stamp_matches_submitted_world_camera_and_revision` | 44.08 |
| `editor_scene_survives_a_rejected_resolve_and_settles_its_fence` | 43.03 |
| `editor_mid_history_edits_do_not_reset_or_contaminate` | 42.06 |
| `editor_world_activation_expires_a_held_publication` | 40.63 |
| `editor_ambiguous_present_keeps_scene_and_resolve_values` | 26.80 |
| `editor_ambiguous_resolve_quarantines_and_teardown_recovers` | 26.85 |
| `editor_armed_resolve_failure_is_discarded_when_the_scene_is_rejected` | 26.89 |
| `editor_ambiguous_scene_stops_before_resolve_and_present` | 26.90 |
| `editor_stale_publication_epoch_is_admitted_as_a_hold_before_encode` | 26.93 |
| `lighting_status_failure_is_observed_at_pass_shutdown` | 33.08 |
| `held_publication_keeps_the_last_accepted_lighting_attempt` | 33.50 |
| `accepted_scene_commits_lighting_once_and_discard_commits_nothing` | 33.67 |
| `stale_publication_epoch_is_rejected_before_encode` | 20.27 |
| `accepted_resolve_commits_history_and_exposure_exactly_once` | 8.18 |
| `rejected_resolve_preserves_exposure_and_retained_picture` | 7.00 |
| `capacity_busy_later_stage_keeps_the_earlier_accepted_value` | 2.74 |
| `three_ordered_submissions_settle_one_value_each` | 2.72 |
| `ambiguous_submit_quarantines_and_stops_admission` | 2.67 |
| `render_stage_result_is_value_only_ordered_and_aggregated` | 16.9 µs |
| `credit_bound_covers_two_logical_frames_of_three_stages` | 3.2 µs |

**Fixed-cost evidence.** Five editor leaves with different flows land within 0.13 s of each other (26.80–26.93). The scenario body is nearly free; ≈26.8 s is `boot()` — window, RHI device, fresh Slang session, and the editor/grid/render program set. The 40–58 s leaves are that plus 13–31 s of real frames; `review_focus` is 26.8 + **73.6 s**, worth investigating as a defect (it resizes to 1281×721 and replaces the world; keep the odd extent, look for repeated re-creation).

### 1.4 Why per-leaf, and why the fixture is the cause

`Fixture::initialize` (`Settlement.Tests.cpp:28-44`) calls the singleton `IShaderService::initialize()` + `IRhiService::initialize()`, and `Fixture::shutdown` (`:46-50`) calls **`m_rhi->shutdown()` and `m_shaders->shutdown()`**. Every leaf therefore destroys and recreates the device and the Slang session. That is the 20–33 s per leaf, and it is why entry merging cannot help: the leaves are in one process already.

### 1.5 What merging can and cannot buy

| operation | saves | why |
|---|---|---|
| Merge CTest **entries** (`backend`+`codec`+`negative_gates`) | 1.3 + 3.5 + ~0 ≈ **2-3 s** | startup only; leaves still create devices |
| Merge **leaves** that each build a device/session and compile new entry points | ~0, possibly negative | the tree already measured a shared Slang session making program creation **10× slower** (`app/CMakeLists.txt:148-155`); do not repeat that |
| Merge **leaves that share one already-initialized pass and compile no new entry points** (same `GridPass`/same programs, different staged world) | up to ~20 s per eliminated leaf | device/program creation paid once |
| Merge leaves that need a **fresh app** after an ambiguous submit | **~0** | `m_submit_quarantine` parks admission until teardown (`App.Renderer.cpp:705-715`) |
| Delete a leaf that never runs | 0 s | see §3 |

---

## 2. Merge candidates, with exact ranges

### 2.1 Safe leaf merges (same subject, sequential sub-cases, one fixture)

**(a) `world_lighting_scalar` — split the probe, keep the gate.** `App.WorldLighting.Scalar.Tests.cpp:1866-1968` runs 10 warmup + 240 full-size frames and asserts only `m_milliseconds > 0` plus grouped-vs-total consistency (`:1958-1961`). The histogram is diagnostic; the consistency assertion is a real instrumentation gate.
* Keep a **cheap** gate: one accepted attempt, assert `|Σgroups − total| ≤ 1e-3·total + 1e-3` and `total > 0`. ~2.5 s.
* Move the 250-frame probe to an opt-in entry `world_lighting_scalar_diagnostic` (filter `app/world_lighting_scalar/scalar_pilot_full_size_timing_probe`), labeled `gpu_validation`.
* Saving: **−42…45 s** serialized; gate retained.

**(b) `world_lighting_backend` + `world_lighting_codec` + negative gates → one `world_lighting_codec` entry.** Both are value/gate leaves on the same shader module set. Saving ≈ **2-3 s**, four fewer slots. Low value; do it only as part of the negative-gates deletion.

**(c) Settlement non-editor world-staging leaves — conditional.** `held_publication…` (33.5), `accepted_scene…` (33.67), `lighting_status_failure…` (33.08), `stale_publication_epoch_is_rejected_before_encode` (20.27) each construct `Fixture` + `GridPass` (`Settlement.Tests.cpp:465-520`). A shared `GridPass` that stages a new world per sub-case compiles no new entry points, so it is the one merge that escapes the 10× trap. Expected **−40…−90 s**, but only if the four flows tolerate a shared pass; `held_publication` and `lighting_status_failure` deliberately exercise publication/status state. **Gate:** measure first (one merged leaf vs the four originals); accept only if the merged leaf is < 70 % of the sum and all assertions are retained.

**(d) Material particle-surface outlier.** `particle_surface_packed_boundary_coverage` (`Material.Tests.cpp:9968`) is 37.55 s vs 10.75 s for the next leaf; it runs 3 spans × 7 layouts × 2 frames at 128² (≈0.9 s per cohort). Reducing layouts or spans is a real coverage decision: each layout has a distinct assertion. **Do not trim blindly.** Bounded option: drop the two `partitioned-*` layouts only if their assertions are duplicated by `liquid`/`solid` at the same span (verify in the leaf body), saving ≈10 s, not 30.

### 2.2 Not safe (despite the audit's suggestion)

**Editor ambiguous family** (`Settlement.Tests.cpp:1766-1904` + `:2074`): four leaves, 26.8-26.9 s each. Each ends with `renderer.checkFrameAdmission() == state_not_recoverable` and `m_submit_quarantine` is cleared only by teardown. A merged leaf must construct four `SettlementEditorApp` instances → four boots → **≈0 saving**. Either leave it, or add a test-only quarantine-reset seam (mirroring `setInjectedStageSubmitFailureForTest`, `App.Application.Editor.cppm:130`) that clears `m_submit_quarantine` *and* the editor's latched frame error — only then is the −80 s real. That seam is a production-file test hook; recommend **not** doing it for 80 s.

**Editor leaves in general** (11 leaves, 462 s): each boots a fresh `ApplicationEditor` and compiles new programs; the 10× Slang finding applies. Leave them, or relocate the family (§4.6).

### 2.3 Process-level CTest merges (seconds only)

`functional_gpu` (1.9), `services_gpu` (5.5), `asset.gpu_caches` (6.6), `post_process` (14), `reconstruction` (9), `spatial_grading_gpu` (9.3) — each merge saves 1-3 s of startup and costs a filter edit. Not worth it unless you are already editing the file.

### 2.4 Re-register vs delete

| leaf group | disposition |
|---|---|
| 5 RC cascade orphans in `Scalar.Tests.cpp` (`cascade_storage`, `cascade_lower_levels`, `cascade_retains`, `terminal_sky`, `reflected_cascade_bindings`) | **delete**: they read `cascadeIntervalsForTest()`, which the registered leaf asserts is null |
| 9 HRC orphans (`schedule_visits…`, `counter_exhaustion…`, `source_buffer_contracts…`, `source_and_transport_numeric_status…`, `terminal_traces…`, `source_reports_emission…`, `source_metal…`, `source_hot_opaque…`, `intrinsic_source…`) | run each once (`--run-test app/world_lighting_scalar/<leaf>`); re-register passing ones in **one opt-in** `world_lighting_scalar_extra` entry (≈2.5 s each, not routine), delete failures. `schedule_visits…` is RC-schedule and should be deleted with the five. |
| 6 `particle_orientation_*` (`Material.Tests.cpp:3042-3575`) | run once; if the orientation publication path is live, re-register in the material entry (adds ~6 × 1.5 s); if not, delete with the dead code |
| `grid_staged_visual_accepts_a_translucent_particle_form` (`App.GridPass.Tests.cpp:598`) | keep; it is current work (particle form). Re-register. |
| `exit_code_constant` (`Core.Config.Cli.Tests.cpp:500`) | delete (constant assertion, no behaviour) |
| `grid_terrain_words_initialize_reset_and_republish_after_device_loss`, `grid_source_palette_uses_filtered_texture_mean` (`Asset.Render.Gates.Tests.cpp:5096, 5203`) | these are the two dead filter tokens: run each once; if they pass, re-register and keep the tokens; if they were deliberately dropped, delete the leaves **and** `asset/CMakeLists.txt:135-136` |
| `editor_scene_flow` in the asset filter | it is a group, not a leaf; the comment at `asset/CMakeLists.txt:149-152` says it is recursed from quarantine — leave |
| `Content.Tests` / `Game.UI.Tests` "1 each" | my independent scan could not reproduce them (they are registered by helper patterns); verify with the group count before touching |

---

## 3. Dead leaves and filter tokens: exact treatment

1. Delete the 6 RC-path leaves in `Scalar.Tests.cpp` (5 cascade + `schedule_visits…`) and their file's now-unused helpers (`HrcStageMirror`, cascade input helpers) if nothing else uses them.
2. `asset/CMakeLists.txt:135-136`: remove the two tokens **only together** with the leaves, or re-register the leaves first. Do not remove the tokens while leaving the leaves (they become silently dead).
3. `world_lighting_hrc_negative_gates` (`app/CMakeLists.txt:806-815`, `WILL_FAIL TRUE`): **delete the entry and the two groups** (`App.Tests.cpp:179-180`, `world_lighting_hrc_gate`/`_opacity_gate`, and their probes). Reason: `WILL_FAIL` inverts any nonzero exit, including a crash, so a segfault in a rejected-codec experiment is recorded as a pass — the same evidence is preserved in the plan doc, and the production tagged gate (`world_lighting_codec` filter, already includes `app/world_lighting_hrc_tagged_gate/`) is the must-pass signal check. Saves ~3.7 s and four slots.
4. Verify a token actually selects something before deleting: `ctest --preset clang-dev -N -R <entry>` lists entries only; leaf execution must be read from the log. For a suspected dead leaf, `--run-test <group>/<leaf>` runs it directly and proves it exists and whether it passes.
5. Do not delete leaves from `engine.tests.core`, `frame_stages`, `frame_fence`, `death_lifecycle`, `slow_gates`, `display_window`, the material particle-surface family, the settlement non-editor family, or the asset `gpu_*` shards.

---

## 4. Scheduling plan

### 4.1 Split the label (coverage restoration)

Current state (generated registration): 46 entries labeled `gpu_validation`, **14** set `PPR_TEST_GPU_VALIDATION=1`, **32** are ordinary device tests; 69 entries lock `gpu`. Routine (`-LE gpu_validation`) runs none of the matter gate.

Edits:
* In `lib/engine/tests/app/CMakeLists.txt` (matter entries at 141-430) and `game/CMakeLists.txt` (matter entries around 307-460): replace `LABELS ... gpu_validation ...` with `gpu_device` for every entry that does **not** set the validation environment, **except** entries also labeled `matter_long`, which keep `gpu_validation;matter_long` (so the 797 s `matter_pressure_gpu` and 110 s `matter_pressure_onset_gpu` never enter routine).
* `cmake/Tests.cmake` needs no change (labels are pass-through).
* Presets (`CMakePresets.json`): `clang-dev`, `msvc-dev`, `msvc-live` filters add `exclude: {label: matter_long}` (routine = `gpu_device` matter_fast, no long, no validation); `clang-dev-gpu`/`msvc-dev-gpu` keep `include: gpu_validation` (14 twins + 6 long as today). Add `clang-dev-long`/`msvc-long` with `include: {label: matter_long}` only if you also remove `gpu_validation` from the long entries; otherwise leave the long tests in the validation lane.
* Document the lanes in `codemap.md`/`docs/profiling.md`: routine = correctness + `gpu_device`; validation = debug layers; long = pressure/onset.

Cost: **+135 s** measured matter_fast (`matter_publication_gpu` 21.3, `matter_material_gpu` 12.3, `matter_runtime_gpu` 11.6, …), not the audit's 80 s. Coverage: restores the missing matter gate.

### 4.2 `worldgen_preview` PROCESSORS

Evidence: `whole_world_crops…` (`WorldGen.Preview.Tests.cpp:612`) constructs `ParallelScheduler` with `max(1, min(8, hardware_concurrency()))` = **8 threads**; `bounded_samples…` is single-threaded. The host has 32 cores and CTest runs `-j4` slots. `PROCESSORS 4` (`game/CMakeLists.txt:471`) makes the entry claim all four slots, so it can never overlap the GPU chain.

Change to `PROCESSORS 1` (or 2): the leaf still uses its 8 threads, but occupies one slot, so its 233 s hides behind the serialized GPU chain. Saving **−233 s**. Risk: on a <8-core host it contends with a concurrent GPU entry; guard with a note and use `PROCESSORS 2` there. Verify with `ctest --preset clang-dev -j4 --schedule-random` timing before/after.

### 4.3 Scalar timing probe

See §2.1(a): split the cheap consistency gate (routine) from the 250-frame histogram (opt-in). **−42…45 s**, gate retained.

### 4.4 Negative codec gates

Delete (see §3.3). **−3.7 s**, removes a `WILL_FAIL` crash-mask.

### 4.5 Two-way device concurrency — measured experiment, not a change

Hypothesis: settlement/material/asset are value or pixel assertions, not timing gates; two concurrent bulk entries could overlap their idle host phases.
Protocol: (1) split `RESOURCE_LOCK gpu` into `gpu_bulk_a`/`gpu_bulk_b` for a fixed candidate set (settlement non-editor, material, projection, asset shards) and keep `gpu_timed` exclusive for `frame_stages`, `frame_fence`, `death_lifecycle`, `slow_gates`, `display_window`, timing probes; (2) run 3 A/A matrices (same lock) and 3 A/B matrices; (3) compare per-entry medians and per-leaf value drift (settlement is value assertions; material has absolute-position/quantization leaves); (4) accept only if the chain median drops ≥30 % and no leaf changes value beyond its declared tolerance.
Expected if accepted: bulk ≈970 s over two workers ≈ **550-650 s**. Risk: contention changes a few quantization/position leaves, lengthens watchdog noise, and makes timing-gate entries unreliable if they are accidentally included. Recommendation: **experiment after the safe wins**, and gate it on the value-drift check.

### 4.6 The 17–18 min path (coverage relocation)

Routine currently pays 462 s for 11 editor settlement leaves; the delivery/validation lane (`world_lighting_settlement_gpu_validation`, 542 s) already re-runs the same 22 leaves with debug layers. Proposal: keep **one** editor smoke in routine (prefer `editor_ambiguous_resolve…` 26.85 s, the shortest full-flow case) and move the other 10 (≈435 s) to a dedicated `world_lighting_settlement_editor` entry labeled `gpu_validation` (or `gpu_timed`). Routine settlement becomes ≈171 s; coverage is enforced in the delivery gate, not lost. **This is a coverage-timing move, and it must be a conscious decision.**

### 4.7 Watchdog fail-fast (coordinate with Sol)

Do **not** touch `Core.Concurrency.Channel.cpp:156-231` — that is Sol's deadlock fix. The audit lane owns the harness half: add an opt-in `--watchdog-abort` to `Core.UnitTest.cpp` (default off), aborting after N consecutive reports with no completion (e.g. `--watchdog-timeout 60 --watchdog-abort`), and set it on `engine.tests.core` in `core/CMakeLists.txt` only after Sol's fix lands. Keep the 300 s CTest timeout as the backstop. This converts a deadlock from "300 s + all remaining core leaves silently skipped" into a named failure at ~60 s. Also fix the garbled stall path (`Core.UnitTest.cpp:161` prints a reused buffer after unlock).

---

## 5. Ordered implementation checklist

All edits are CMake/test-only except the opt-in watchdog. Run `cmake --preset clang-dev` after each CMake change; run `ctest --preset clang-dev -j4`.

**Step 0 — baseline (no edit).**
`ctest --preset clang-dev -j4` once; record wall, entry count (`ctest --preset clang-dev -N | tail -1`), and per-leaf timings for settlement/material/scalar from `Testing/Temporary/LastTest.log`.
Acceptance: 37 routine entries, wall 1401±40 s.

**Step 1 — worldgen slot (1 line).**
`game/CMakeLists.txt:471`: `PROCESSORS 4` → `PROCESSORS 1`. Reconfigure, rerun.
Acceptance: wall −230±10 s; `worldgen_preview` still 2/2 passing; total ≥ 1200 s.
Rollback: revert the line.

**Step 2 — scalar probe split (test + CMake).**
Add the cheap consistency leaf; remove `scalar_pilot_full_size_timing_probe` from the `world_lighting_scalar` group (`Scalar.Tests.cpp:2308-2312`); add `world_lighting_scalar_diagnostic` (filter the probe, `LABELS unit engine app gpu_validation`, `RESOURCE_LOCK gpu`, `TIMEOUT 300`).
Acceptance: routine `world_lighting_scalar` ≤ 8 s; the diagnostic entry passes when explicitly run; the consistency gate runs in routine.
Rollback: revert group + CMake entry.

**Step 3 — negative gates deletion.**
Delete the entry (`app/CMakeLists.txt:806-815`), the two group registrations (`App.Tests.cpp:179-180`), and the two probe shaders if unused.
Acceptance: routine −3.7 s; `world_lighting_codec` still includes and passes `app/world_lighting_hrc_tagged_gate/`; no `WILL_FAIL` test remains.
Rollback: restore the entry/registrations.

**Step 4 — dead-leaf cleanup.**
Delete the 6 RC-path leaves; run the 9+6+2 suspects once each; re-register the passing current-path ones (opt-in for scalar extras) or delete; remove the two asset tokens with their leaves.
Acceptance: leaf counts unchanged for every registered group; the required leaf manifest still present; no filter token selects nothing (verify by running each entry's filter and comparing `✅ n/n` to the expected count).
Rollback: per-file revert.

**Step 5 — label split + matter restoration.**
Apply the `gpu_device` relabel (32 entries, long ones keep `gpu_validation;matter_long`), add `exclude matter_long` to routine presets, document lanes.
Acceptance: `ctest --preset clang-dev -N -L gpu_device` lists 26 entries (32 minus 6 long); routine runs the matter_fast shards (spot-check `matter_publication_gpu`); validation preset still runs exactly the 14 debug twins (+ long); routine wall +135±15 s.
Rollback: revert labels/presets (this is the only step that changes coverage).

**Step 6 — measured merges (conditional).**
(a) Settlement non-editor shared-GridPass merge — only if the 4-leaf experiment is < 70 % of the sum with all assertions; (b) material `packed_boundary` trim only if a layout is provably redundant; (c) codec+backend+backend entry merge if convenient.
Acceptance per merge: entry wall ≤ 85 % of before; leaf count after == leaves before (merged sub-cases counted explicitly in the test log); no assertion removed (diff the merged leaf body against the originals).
Rollback: separate commit per merge.

**Step 7 — watchdog (after Sol).**
Opt-in abort + path-copy fix; enable on `engine.tests.core`.
Acceptance: a forced 2-report stall fails at ~60 s and names the leaf; normal core remains 5-6 s.
Rollback: default-off flag.

**Step 8 — two-way concurrency experiment (decision, not a commitment).**
Follow §4.5; write the result into the plan doc, keep or revert.

---

## 6. Honest target

| composition | wall | note |
|---|---|---|
| today | 1401 s (23.4 min) | 37 routine entries, no matter gate |
| Steps 1-4 | **1119 s (18.6 min)** | no coverage change; the audit's #1/#2/#4/#6 |
| Steps 1-4 + label split (Step 5) | **1254 s (20.9 min)** | matter gate restored (+135 s measured) — this is the *honest "no coverage loss"* figure |
| … + relocate 10 editor leaves (keep 1 smoke) | **819 s (13.7 min)** | editor coverage moves to the delivery lane |
| … + two-way bulky concurrency | **~550-700 s (9-12 min)** | experiment; value-drift and watchdog risk |

So: **≈18.6 min with the current coverage set, ≈20.9 min with the missing matter gate restored.** The audit's 17.3 min figure assumes the settlement ambiguous merge, which the quarantine makes impossible without a test-only reset seam; do not budget it. **17–18 min is achievable only by relocating the settlement editor family** (recommended: move 10 of 11, keep `editor_ambiguous_resolve…` as a routine smoke) and running the full family in the delivery gate. **10 min requires relocation + two-way device concurrency**, and its risk is that bulk entries' absolute-value leaves and the watchdog's stall reporting become contention-sensitive; validate before adopting.

## Critical coverage that must remain (do not trade away)

`engine.tests.core` (all leaves; Sol's fix + watchdog), `concurrent_mpsc`/`concurrent_mpmc`, `frame_stages`, `frame_fence`, `death_lifecycle`, `slow_gates`, `display_window`, `engine.tests.sim`, `game.tests.checkpoint_cpu`/`publication_hold_cpu`, the material particle-surface family, the settlement non-editor family (plus one editor smoke if the family is relocated), the asset `gpu_*` correctness shards, and the production tagged-codec gate.
