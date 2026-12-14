# Experimental contact implementation plan

**Goal:** Run the approved admission experiment with the current game controls.
**Architecture:** Startup-only boolean passed through the runtime to each solver.
Only enabled solvers create a contact program and scratch. Reuse the solver's
integration, synchronized dispatch and transactional verdict.
**Tech stack:** C++23, Slang, Slang-RHI, Linux clang-rel.
**Spec:** Approved integration request in this session. No commit.

## Checks

- [x] `Game.Config.Tests.cpp`: resolve omitted, false, true and malformed input.
      Pass the selected value via `Game.Application.cpp` and `MatterRuntime`.
- [x] `Matter.Gpu.cpp`: select one ordinary final stage or four contact stages;
      check allocation lifetime, per-dispatch roots, barriers and accounting.
- [x] `pbmpm/solver.slang` and terrain traversal: reuse the admission shader,
      retaining grazing, relative travel and overflow rejection. Cap after kicks.
- [x] Test paired rows, dispatch counts, default snapshot parity, all four rates,
      repeated 3,480-tick forced runs and both resolutions. Record any rejection.
- [x] Format, build, run serial CTest and check the diff. Remove measurement probes.
