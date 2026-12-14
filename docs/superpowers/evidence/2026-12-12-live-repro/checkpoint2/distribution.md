# Checkpoint 2 — grid mass-gradient redistribution

**Retain redistribution and the water limiter. Checkpoint 2 remains blocked
for visual acceptance.** The candidate reduces late thin
neighborhoods and connected linear groups below both references. The
[particle crops](distribution.png) still show ordered arcs. It does not
recover water impact energy, and it increases some measures of magma
clustering. [Scoped patch](final.diff) against `fb816633`.

| Artifact | Numerical target | Visual acceptance |
|---|---|---|
| Water crest bridges | Met: tick 180 void 18.25 cells², 29 detached; no change from limiter only | Open: closed wake and impact over-damping remain |
| Magma thread separation | Met: 33 thin at 3480, 32–33 across the five late samples | Open: ordered arcs persist and late P1 enclosed below-threshold pixels rise 1,272 → 1,363 |

## What changed

Round 2 found only six late magma threshold flips between native and
isotropic presentation. The pattern is already in the rows. Mechanism B
uses the frozen 3×3 final gather instead of constructing a neighbor list.
For liquid rows of exactly 0.25 cell² and viscosity above 1, accumulate
`M = Σ wᵢ mᵢ` and `q = Σ wᵢ mᵢ (nodeCenterᵢ − position)` in stencil order
from existing fixed-point masses. The centroid points toward denser nodes.
Move opposite it by `−0.001 smoothstep(0.9, 1, M/(4m)) q/M` for M > 0;
limit the length to 0.0025 cell per substep. Four samples per cell give
the nominal mass 4m. Sparse support fades out; uniform node mass has zero
first moment. The grid includes other materials. This is not a pairwise
or center-of-mass conserving operation.

The adjusted leg goes through the usual shape, body, terrain and guardian
path. It is not added to carried velocity, D or J. The water scatter
limiter stays in place. No additional buffer, pass, inter-thread reduction
or synchronization. [SPIR-V](distribution-spirv.csv) has the same 12 atomic
integer adds and three control barriers per entry; fused1 and fused1Wave
each grow by 2,144 bytes. These are static counts, not GPU timings.

## 48-cell bed, K5, eight substeps

`verified-before` = off; `verified-after` = limiter only; `0.001_0.9_1.0`
= limiter plus redistribution. Water is **byte-identical** to limiter only
at all ten saved ticks. Magma entries are limiter only → candidate.
Void and vertical gap are four-phase areas in cells²; detached is the
integer-origin count outside the largest component, not a particle count.
RMS is in m/s. See [all rows](distribution.csv) and [logs](distribution.log).

| Liquid / tick | Void | Gap | Detached | Thin | Anisotropy | RMS |
|---|---:|---:|---:|---:|---:|---:|
| Water 90 | 4.3125 | 8 | 0 | 0 | .33311 | 9.28970 |
| Water 180 | 18.25 | 120.25 | 29 | 25 | .43757 | 3.50446 |
| Water 360 | 59.3125 | 14.75 | 57 | 74 | .46716 | 1.81020 |
| Water 660 | 70.4375 | 13.0625 | 39 | 72 | .44609 | .51944 |
| Water 3480 | 78.4375 | 5.125 | 19 | 70 | .44764 | .02900 |
| Magma 90 | 4.75 → 4.875 | 0 → 0 | 1524 → 1524 | 18 → 18 | .29179 → .29161 | 6.98900 → 6.98793 |
| Magma 180 | 21 → 21.0625 | 117.125 → 116.25 | 1442 → 1441 | 38 → 36 | .51070 → .50711 | 2.44152 → 2.42964 |
| Magma 360 | 21.875 → 24.375 | 62.125 → 62 | 1405 → 1409 | 28 → 28 | .50826 → .50545 | 1.47347 → 1.48350 |
| Magma 660 | 58.875 → 51.125 | 72.5 → 64.9375 | 115 → 117 | 27 → 26 | .52254 → .52574 | .96823 → .95122 |
| Magma 3480 | 73.625 → 72.9375 | 10.9375 → 7.75 | 6 → 33 | 51 → 33 | .47541 → .48979 | .02089 → .02081 |

Thin means ≤2 neighbors within 0.75 cell and second-moment contrast >0.9.
As a separate strand proxy, connect all high-contrast rows within that
radius, counting components with at least four members. This can join
curves; it is not a visual segmentation. At 3480, off / limiter / candidate
give **34 / 51 / 33 thin**, **45 / 50 / 40 groups**, 315 / 304 / 265
members and longest groups of 20 / 17 / 20. At [five ticks 3420–3540](late.csv)
the candidate stays at 32–33 thin and 39–41 groups, versus 34–36 and 45 off,
51 and 50 with the limiter. These are correlated samples of one bed.
Rows with a neighbor closer than 0.25 cell rise from 1041 to 1167 at 3480.
Detached counts over that window are 4, 4, 33, 33, 4 versus 6 throughout.

The integer-origin largest hole at 660 rises 4.75 → 26.25. With an
[8×8 grid of probe origins](phases.csv), mean largest falls 19.67 → 17.42
while worst rises 33.25 → 37. At 3480 mean largest falls 8.89 → 5.92 but
worst rises 12.25 → 17. The four-phase improvement is not uniform.

Of 16 settings, 11 passed the focused assertion set. Gain .0015 reduces
late thin to 30 but raises four-phase void to 85.06, worse than off (82.75).
Gain .002 fails the tick-180 assertion. Raising support thresholds to
1–1.05 at .001 leaves 49 thin; .02 there gives 28 but fails impact.
At .01 and .975–1.025, 32 thin coincide with 53 groups and 85.81 void.
The selected setting improves both late counts without increasing late
four-phase void. Two mislabeled staging attempts were discarded and rerun
after fixing the gain substitution; the 16 archived settings were checked
against the actual shader literals.

## Verification

[Eight Linux Vulkan CTests](dist-gates.log) passed in 486.15 s, including
pachinko 8.32 s and the no-hole leaf 10.72 s. The flight controls passed:
water unchanged, magma fall 39.92749 → 39.92802 cells and boosted horizontal
travel 99.22647 → 99.22586. A separate instrumented executable captured
the production K2 stage/tick/restored particle arrays at each comparison.
[All 15,552 bytes](distribution-replay.csv) match off and limiter only,
including the mapped case. The extended replay matched all 50 full
[candidate files](distribution.sha256). Windows/D3D12 unrun.

[Full pressure rerun](dist-pressure.log): **1/1 passed in 458.70 s**,
CTest exit 0, timeout 2,750 s. At tick 3,700 after the dig: 21,731 rows,
max |d| 0.0214267746, max |D| 0.00931703765, max |F| 1.
The first candidate run was stopped by SIGTERM (143), not a test failure.
`PPR_TEST_GPU_VALIDATION` was already unset, but the game fixture defaults
both validation modes on. The rerun explicitly unset the variable and
disabled the Khronos layer for this process only. Loader diagnostics confirm
the exclusion. The prior 916.78 s limiter run logged both modes enabled,
so these timings are not a solver performance comparison.

The [P1 four-footprint readback](distribution-p1.csv) covers both liquids,
all five ticks, both configurations and three orientations. All six
invocations passed. No above-threshold pixel had zero averaged source or
zero averaged conic in 60 records. All 15 water images match byte-for-byte.
In [native magma](distribution-p1.png), enclosed below-threshold pixels
change 0 → 0, 184 → 117, 139 → 130, 1331 → 1315 and **1272 → 1363**.
At 3480 enclosed source-zero pixels fall 843 → 759. There is no uniform
rendered improvement. As in [round 2](round2.md), this tests the actual
single-sample entry on frozen rows before upscale, with clear visibility
and no terrain occluders. It does not test final gameplay composition.

## Reproduction from the checkout root

The archived `before` and `after` modes reconstruct the off and limiter-only
shaders. `distribution` uses the working tree. The off impact leaf returns
255 after writing the snapshots. `dist-first` was the original .02 trial;
below it is regenerated from the final source with the same constants.

```sh
e=docs/superpowers/evidence/2026-12-12-live-repro/checkpoint2
b=/tmp/opencode/verified-before
a=/tmp/opencode/verified-after
d=/tmp/opencode/cp2-dist
c=$d/0.001_0.9_1.0
q=/tmp/opencode/cp2-dist-check
cmake --build out/build/clang-dev --target engine.tests.app game.tests -j16
for entry in fused0 fused1 fused0Wave fused1Wave; do
  slangc assets/shaders/pbmpm/solver.slang -entry "$entry" -stage compute -target spirv -o "/tmp/opencode/$entry.spv"
done
python3 "$e/replay.py" before "$b"
python3 "$e/replay.py" after "$a"
python3 "$e/diffusion.py" /tmp/opencode 0.02_0.9_1.0
mv /tmp/opencode/0.02_0.9_1.0 /tmp/opencode/dist-first
python3 "$e/diffusion.py" "$d" 0.001_0.9_1.0 0.005_0.9_1.0 0.1_0.9_1.0
python3 "$e/diffusion.py" "$d" 0.001_1.0_1.05 0.005_1.0_1.05 0.02_1.0_1.05 0.1_1.0_1.05
python3 "$e/diffusion.py" "$d" 0.0005_0.9_1.0 0.00075_0.9_1.0 0.0015_0.9_1.0 0.002_0.9_1.0
python3 "$e/diffusion.py" "$d" 0.001_0.975_1.025 0.002_0.975_1.025 0.005_0.975_1.025 0.01_0.975_1.025
python3 "$e/distribution_metrics.py" "$b" "$a" /tmp/opencode/dist-first "$d"/*
python3 "$e/distribution_probe.py" "$q" "$b" "$a" "$c" "$d/0.0015_0.9_1.0"
python3 "$e/distribution_metrics.py" "$q"/*/
sha256sum "$q"/*/fork.bin
python3 -B "$e/phase_check.py" "$b" "$a" "$c" > "$e/phases.csv"
CP2_STRANDS=distribution.png python3 "$e/strands.py" "$b" "$a" "$c"
python3 "$e/p1.py" /tmp/opencode/cp2-p1 "$c" "$d/0.0015_0.9_1.0"
python3 "$e/p1_metrics.py" /tmp/opencode/cp2-p1/0.001*_0.9_1.0-* > "$e/dist-p1.csv"
python3 "$e/conic.py" /tmp/opencode/cp2-p1 0.001_0.9_1.0 0.0015_0.9_1.0 > "$e/dist-conic.csv"
CP2_ALL_TICKS=1 python3 "$e/p1.py" /tmp/opencode/dist-p1 "$a" "$c"
python3 "$e/p1_metrics.py" /tmp/opencode/dist-p1/*/ > "$e/distribution-p1.csv"
python3 "$e/check_distribution.py" /tmp/opencode
ctest --test-dir out/build/clang-dev -R '^(game.tests.element_calibration_gpu|engine.tests.app.(particle_pachinko_gpu|matter_(fork_gpu|material_gpu|adapter|contact_gpu|schedule_gpu|constitutive_gpu)))$' -V -O /tmp/opencode/dist-gates.log
env -u PPR_TEST_GPU_VALIDATION VK_LOADER_LAYERS_DISABLE=VK_LAYER_KHRONOS_validation VK_LOADER_DEBUG=layer ctest --test-dir out/build/clang-dev -R '^game[.]tests[.]matter_pressure_gpu$' --timeout 2750 -V -O /tmp/opencode/dist-pressure-normal.log > /tmp/opencode/dist-pressure-normal.out 2>&1
```
