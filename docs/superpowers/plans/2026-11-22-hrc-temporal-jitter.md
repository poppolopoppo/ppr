# HRC Temporal Jitter and Short-History Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Reduce moving-particle temporal aliasing and fixed-ray spatial staircases/starbursts without giving up the single-shot HRC transport or reintroducing the prior-field leak.

**Architecture:** Jitter only the traced/seed sample positions using a per-accepted-frame phase, then accumulate the bridge CH over a short, clamped history. Transport remains single-shot; history is a presentation/quality filter, not a replacement for the cascade. The face-aware prior gather from the previous plan remains the only multibounce path.

**Tech Stack:** Slang, C++23 modules, Slang-RHI, PPR GPU probes and nsys.

**Spec:** User report of particle temporal aliasing and fixed-ray staircases/starbursts, plus the reference HRC's deterministic limitation for small features.

## Global Constraints

- Do not return to RC's quarter-probe schedule; HRC stays per-frame.
- The history is short and clamped; a moving emitter/particle must not leave an unacceptable trail.
- The sealed-wall and face-aware feedback gates from the previous plan remain mandatory.
- History must reset or be rejected on world replacement, transport switch, and accepted-field discontinuity.
- Jitter amplitude is a bounded fraction of the 2-cell base spacing, not a free scene knob.
- Measure before and after; no unmeasured quality or cost claim.

## Review Focus

- **Ghosting:** history weight must be small enough that particle motion does not smear; validate against per-submission references.
- **Static convergence:** a static scene should converge to the deterministic HRC result, not drift or darken.
- **Sealed walls:** jitter must not cross a wall or re-open the leak fixed by the face-aware gather.
- **History ownership:** candidate/accepted history must follow the existing publication fence; no in-flight overwrite.
- **Performance:** jitter and history must not reintroduce per-cell prior sampling; measure frame median/p95.
- **Aliasing metric:** “looks smoother” is not evidence; use a fixed flicker/edge metric and worst crops.

---

### Task 1: Capture the aliasing baseline before changing the algorithm

**Files:**
- Artifacts only; no production edit.

- [ ] **Step 1: Record fixed scenes**

Capture HRC at the Lighting Lab with: a static emitter, a moving particle emitter, a small 1-cell light, and a sealed room with exterior sky. Record frames/timestamps and the existing scalar/bridge output.

- [ ] **Step 2: Define the comparison**

For each scene, record:
- per-submission temporal variance at fixed receiver cells (particle scene),
- edge/staircase transect across a shadow boundary (spatial),
- worst crops around a small emitter/starburst,
- frame median/p95 and HRC submission labels.

- [ ] **Step 3: Commit the artifact manifest**

```bash
git add <artifact manifest or notes only>
git commit -m "test: record HRC aliasing baseline"
```

### Task 2: Add a per-frame jitter phase

**Files:**
- Modify: `lib/engine/app/renderer/App.Renderer.WorldLightingPass.Transport.cpp` (`HrcStageFrame` and stage init)
- Modify: `lib/engine/app/renderer/App.Renderer.WorldLightingPass.cppm` (`WorldLightingFrame` if needed)
- Modify: `assets/shaders/world_lighting_hrc.slang`
- Modify: test mirror in `lib/engine/tests/app/App.WorldLighting.Codec.Tests.cpp`
- Test: `scalar_pilot_full_size_accepts_and_publishes` or a new reduced test

**Interfaces:**
- Consumes: accepted attempt/frame identity already available to the pass.
- Produces: `HrcStageFrame::m_jitter_phase` (or equivalent) and a shader helper:
  ```slang
  float2 hrcJitter(uint sequence);
  ```
  The phase is a deterministic golden-ratio value in `[0,1)`; amplitude is a fixed fraction of the base probe spacing.

- [ ] **Step 1: Extend the stage frame ABI**

The current 48-byte struct is full. Extend it to 64 bytes with a checked `uint m_jitter_phase` (and reserved padding) or a deterministic `uint m_accepted_frame`; update the C++ static asserts and the test mirror offsets.

- [ ] **Step 2: Test the phase schedule**

Add a CPU or shader probe test asserting:
- successive accepted frames produce distinct phases,
- the phase is stable for one accepted submission,
- resetting the world restarts the schedule.

- [ ] **Step 3: Apply jitter only to base sampling**

Offset `hrcPoint`/seed/probe positions by the phase-derived sub-cell offset in the traced levels. Do not jitter merge-up/down lattice arithmetic or the bridge's probe mapping. Keep the reference parity/rotation structure.

- [ ] **Step 4: Verify no geometry change**

Run the sealed-wall and colored-slab tests. Expected: unchanged within the existing tolerance; jitter only changes sample locations, not composition.

### Task 3: Add a short clamped bridge history

**Files:**
- Modify: `lib/engine/app/renderer/App.Renderer.WorldLightingPass.Transport.cpp` (allocate two bridge CH fields or a separate history)
- Modify: `lib/engine/app/renderer/App.Renderer.WorldLightingPass.cpp` (rotation/reset)
- Modify: `assets/shaders/world_lighting_hrc.slang` (bridge accumulation)
- Test: new GPU probe or full-size publication test

**Interfaces:**
- Produces: `g_hrc_history`/candidate history record and a fixed blend:
  ```slang
  output = lerp(previous, current, kHistoryWeight);
  ```
  Proposed starting value `kHistoryWeight = 0.25` (4-frame time constant) with clamping to the current neighbourhood or a declared rejection rule.

- [ ] **Step 1: Write the static convergence test**

Seed a deterministic bridge field, run several accepted frames of a static scene, and assert the history converges to the deterministic bridge within packing tolerance and does not drift below/above it.

- [ ] **Step 2: Write the motion rejection test**

With a moving/occluded source, assert the history contribution is rejected or bounded when the current field changes beyond the declared threshold; record the first-frame direct-response difference with feedback off.

- [ ] **Step 3: Implement history rotation**

Use the existing accepted/candidate publication discipline. The history must not alias the candidate being written; a reused status slot must not inherit the previous world's field.

- [ ] **Step 4: Run the alias baseline comparison**

Repeat Task 1 captures. Expected improvement: particle temporal variance and small-emitter staircase/starburst metrics improve; static scenes and sealed walls unchanged. If not, stop and report the measurement rather than widening history.

### Task 4: Bounded tuning and handoff

- [ ] **Step 1: Sweep only the declared knobs**

Test jitter amplitude (e.g. 0.125, 0.25, 0.5 cell) and history weight (0.2, 0.25, 0.35) on the same captures. Do not change base spacing, traced levels, or bridge order during this sweep.

- [ ] **Step 2: Record worst cases**

Report worst particle trail, worst small-emitter modulation, worst sealed-wall energy, and frame median/p95 for each arm.

- [ ] **Step 3: Stop conditions**

- Static or sealed-wall result changes beyond tolerance.
- Moving particles leave a trail above the agreed threshold.
- Frame median/p95 regresses beyond the measured pre-change range.
- The prior per-cell/per-trace sampling cost returns.

- [ ] **Step 4: Commit only if the complete candidate passes**

```bash
git add assets/shaders/world_lighting_hrc.slang \
        lib/engine/app/renderer/App.Renderer.WorldLightingPass.Transport.cpp \
        lib/engine/app/renderer/App.Renderer.WorldLightingPass.cpp \
        lib/engine/app/renderer/App.Renderer.WorldLightingPass.cppm \
        lib/engine/tests/app/App.WorldLighting.Codec.Tests.cpp \
        lib/engine/tests/app/App.WorldLighting.Cascade.Tests.cpp
git commit -m "lighting: jitter HRC base sampling and accumulate short bridge history"
```
