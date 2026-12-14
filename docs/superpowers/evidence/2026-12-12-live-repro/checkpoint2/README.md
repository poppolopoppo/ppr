# Checkpoint 2 — water character first

**Latest:** [32×4 emitter contact trial](contact32/README.md).
The authorized K5 split ran in isolated binaries. B failed swept
validation before the first impact window. Keep the working tree at O.

Previous: [Contact geometry, lattice measurements and explicit stability](lattice/README.md).
The half-pitch proposal is withdrawn.

**Decision: critical regression.** O is the water reference. Both L and C
are rejected. [Reassessment and mandatory offline character gate](character/README.md)
supersede every earlier acceptance below. The tree is back to O; `final.diff`
contains the baseline pachinko gate and evidence, no solver hunks.

Previous: [Current-map acceptance, attribution and doubled support](study/README.md).
Previous: [Explicit surface energy — BLOCKED on element calibration](energy/README.md).
Previous: [Frozen liquid cohesion — BLOCKED on strand growth](cohesion/README.md).
Previous: [Solver volume resolution sweep — reject 2× and 4×](rendering/volume/sweep.md).
Previous: [Solver volume A/B — partial reduction, keep opt-in](rendering/volume/README.md).
Previous: [Continuous particle core A/B — rejected, holes still open](rendering/core/README.md).
Previous: [Four-story per-stage readback and constrained conic A/B](rendering/interior.md).
Design basis: [Rendering review, live P1 A/B and GPU costs](rendering/README.md).
Historical: [Round 3 — grid-mass redistribution](distribution.md).
Earlier: [Round 2 — strength sweep, energy split, P1 and pressure](round2.md).
The following is the initial round's record. Round 2 supersedes the
coverage and pressure limitations below.

Linux, Clang Dev/Vulkan, RTX 2080, `main` at `fb816633` plus the uncommitted
Lighting Lab reproducer. The historical simulation experiment below is
rejected. The existing suite and repro edits are separate.

## What changed

At scatter, reduce the symmetric traceless part of the constrained liquid
affine displacement by up to half, with a smooth transition over principal
strain 0.00225–0.0045 per substep. This is a dissipative transfer choice,
not a position correction. It preserves translation, trace and skew in exact
arithmetic. The threshold is empirical. The operation runs at each constraint
transfer, so the net attenuation depends on iteration count. No new buffers,
neighbour search, dispatch or synchronization. No speed cap.

The scope is nominal pitch ≤ 0.5 cell, i.e. reference area ≤ 0.25 cell².
The fork oracle tests unit-area particles **both** with and without a material
table. An initial table-presence gate failed its mapped replay (stage 3,
position error 0.00511 vs 0.000008 allowed). The area gate treats both
representations alike. The loaded calibration (`liquidResponse`) seeds 8×8
particles with area 0.25, the same as the live liquids. The old K2 pool
no-hole test uses unit area, so it remains a compatibility check; the new
K5 test exercises the changed transfer. No oracle or calibration changes.

Endpoint friction alone failed to consistently improve both liquids. Close-pair
redistribution improved nearest-neighbour spacing but could turn open wakes
into large enclosed gaps. A trial that passed at tick 180 failed at 179 and
181. Its extra sparse buffers and all trial code were removed.

## Reproduce

From the root after applying `final.diff` to the base (or use this working
tree), with the configured Linux development environment:

```sh
e=docs/superpowers/evidence/2026-12-12-live-repro/checkpoint2
cmake --build out/build/clang-dev --target engine.tests.app game.tests -j16
for entry in fused0 fused1 fused0Wave fused1Wave; do
  slangc assets/shaders/pbmpm/solver.slang -entry "$entry" -stage compute -target spirv -o "/tmp/opencode/$entry.spv"
done
ctest --test-dir out/build/clang-dev -R '^(game.tests.element_calibration_gpu|engine.tests.app.(particle_pachinko_gpu|matter_(fork_gpu|material_gpu|adapter|contact_gpu|schedule_gpu|constitutive_gpu)))$' -V -O /tmp/opencode/impact-verified.log
python3 "$e/replay.py" before /tmp/opencode/verified-before
python3 "$e/replay.py" after /tmp/opencode/verified-after
python3 "$e/measure.py" /tmp/opencode/verified-before /tmp/opencode/verified-after > "$e/metrics.csv"
python3 "$e/maps.py" /tmp/opencode/verified-before /tmp/opencode/verified-after
VK_LOADER_DISABLE_DYNAMIC_LIBRARY_UNLOADING=1 LD_PRELOAD=libX11.so.6 LSAN_OPTIONS=suppressions=/home/bek/Projects/ppr/cmake/sanitizers/nvidia.lsan.supp ./out/build/clang-dev/game/app.game --display.width 1280 --display.height 720 --worldgen-profile lighting_lab_repro --repro-ticks 180 --capture-frame /tmp/opencode/impact-live-verified.png --no-focus-throttle
```

`before` intentionally exits 255 at the new assertion **after** writing its
50 snapshots; `after` exits 0. End-to-end times 98.07 / 99.43 s respectively
under concurrent GPU load, not a performance benchmark. Full rows are in the
two output directories; `before.sha256` and `after.sha256` cover all five
pools. A separate replay matched all 50 payloads per side (excluding the
52-byte header, whose terrain origin was corrected to 2.5,2.5). For tick 180
both headless liquid blocks matched the live GPU dumps byte-for-byte, before
and after: 3,072 × 96 bytes each at live offsets 40 + 96 × {3072,6144}.
The headless clock counts completed, published ticks, including a snapshot
before the first submit. The live capture alone does not establish exact tick.
Live run exited 0 with the repository Vulkan/LSan environment. Without that
environment, an earlier run captured the same rows but exited 1 with 60,617
leaked bytes reported in 814 allocations at shutdown.

## Results

**Checkpoint 2: blocked for visual acceptance.** [Raw centres](maps.png)
show a much shorter water crest but visible ordered strands in both liquids.
See also the [live frame](live-t180.png). This is a tested candidate, not
evidence that both artifacts are fixed.

Final build and all four Slang SPIR-V entry compiles exited 0. CTest 8/8,
464.92 s: fork 148.54, pachinko 13.86, contact 49.14, material 65.20
(including pool/no-hole 10.30), constitutive 7.60, schedule 7.76,
adapter 4.72 and loaded calibration 168.08 seconds. Full output:
`/tmp/opencode/impact-verified.out`. The format batch `python3 scripts/format_cpp.py --mode fix`,
`python3 scripts/format_cpp.py` and `python3 scripts/check_semantic_style.py --files lib/engine/tests/app/App.MatterGpu.Tests.cpp`
returned 0/0/0; 61 nonblocking style advisories. `git diff --check` and
`git apply --cached --check` of `final.diff` on an isolated base index
passed. The formatter also reflowed the existing tick-320 condition and
Lighting Lab seeding calls; these are outside `final.diff`. No Windows,
full pressure, frozen-renderer coverage or isolated GPU timing run.

`before.log` and `after.log` use the archived integer-origin 0.5-cell probe
lattice, support radius 0.375, eight-connected air and liquid. `metrics.csv`
averages four phases (offsets 0 and 0.25 per axis). Areas below in cells².
Gap counts empty vertical spans longer than three probes between occupied
probes, omitting columns crossing stairs. It includes open and enclosed
spaces and can include splash trajectories. Neither measure is a pixel count.
Terrain inside a sealed wake can contribute to the enclosed total.

| Tick | Water void, 4 phases | Water gap, 4 phases | Magma void, 4 phases | Magma gap, 4 phases |
|---:|---:|---:|---:|---:|
| 0 | 0 → 0 | 0 → 0 | 0 → 0 | 0 → 0 |
| 90 | 12.56 → 4.31 | 42.38 → 8.00 | 5.38 → 4.75 | 0 → 0 |
| 180 | 35.63 → 18.25 | 679.25 → 120.25 | 23.88 → 21.00 | 110.13 → 117.13 |
| 360 | 118.44 → 59.31 | 410.88 → 14.75 | 25.19 → 21.88 | 66.94 → 62.13 |
| 660 | 150.00 → 70.44 | 31.63 → 13.06 | 53.38 → 58.88 | 72.31 → 72.50 |
| 3480 | 141.19 → 78.44 | 14.38 → 5.13 | 82.75 → 73.63 | 10.69 → 10.94 |

**Water crest-bridge holes:** improved. At tick 180 the integer-origin
detached probe count fell 456 → 29, largest hole 3.75 → 1.00 and occupied
probes 2,942 → 2,843. Largest hole over 178–182 was 1.50 after. Impact
motion changed substantially: RMS speed 7.00 → 3.50 m/s at 180. This is a
tradeoff, not proof that every dissipated motion was spurious.

**Magma thread separation:** mixed. At 180 there are two main streams around
the stairs, not a single pool. At 3480 the largest integer-phase hole fell
13.75 → 10.50 and detached probes 21 → 6. Mean local second-moment anisotropy
fell 0.484 → 0.475, but the count of thin neighbourhoods (one or two neighbours
within 0.75 cell, eigenvalue contrast > 0.9) rose 34 → 51. Late improvement
in some coverage metrics does not establish elimination of filaments.

At 100 ticks the four control centroid translations matched exactly across
both runs. Unboosted/boosted water fell 38.510/38.532 cells, magma
39.927/39.935, versus 40.782 analytic. Boosted x travel 97.929 and 99.226
versus 100 ideal. This preserves existing fixed-point drift, not ideal motion.

Scratch comparisons (not registered gates): the old 16-cell single splitter
at 180 gave water void 56.50 → 38.25, detached 135 → 29; magma 9 → 7,
detached 0 → 0. See `splitter-*.log`; both scratch runs exit 255 because
the 48-cell thresholds are inapplicable. On the 48-cell bed K2 water
50.25 → 35.25 and magma 169.25 → 81.75 also miss the K5 thresholds.
K10 stopped at the K5 flight assertion on both sides (35.650 cells).
These experiments used `/tmp/opencode/impact-old.py` with `IMPACT_MODE`
unset, `2`, or `10` and the earlier table-backed candidate, which produces
the same K5 payloads on these quarter-area rows.
