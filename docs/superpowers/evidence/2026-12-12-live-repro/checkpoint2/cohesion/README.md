# Checkpoint 2 — frozen liquid cohesion: BLOCKED

Reject this simulation trial. It passes the existing impact assertions but
violates the requested no-strand-growth condition. Neither liquid shows
sustained closure of long thin voids. The accepted limiter and redistribution
remain the baseline. The [patch](../final.diff) includes the experiment as
an isolated stager and audit only, not a change to the default solver.

## What was measured

The [rendering sweep](../rendering/volume/openings.csv) classified 71 long
thin observations, **all sand**. It did not establish that all dark regions
are simulation air. The 48-cell headless liquid test is a different bed
from the four-story 60-cell drop. We used its frozen water and magma rows
to measure the liquid intervention independently.

A = [accepted redistribution](../distribution.md); B = [pair trial](pair.slang).
Values are A → B. Areas in cells². The four half-pitch probe phases use
the existing `measure.py` coverage and eight-connected exterior rule.
Thin voids are enclosed components spanning ≥3 cells with area divided by
longest axis span ≤1 cell. `Largest` averages the largest enclosed component
of each phase. `Chain` is the longest connected high-contrast neighborhood
in the existing 0.75-cell particle graph, measured in particles. These
are proxies: terrain and wakes can count as voids. They are not ground-truth
labels of unwanted air.

| Liquid | Tick | Thin void area | Largest | Chain |
|---|---:|---:|---:|---:|
| Water | 0 | 0 → 0 | 0 → 0 | 0 → 0 |
| Water | 90 | 0 → 0 | .625 → .625 | 28 → 28 |
| Water | 180 | .375 → .375 | 1.1875 → 1.25 | 16 → 16 |
| Water | 360 | 6.5 → 6.5 | 5.6875 → 7.75 | 15 → 18 |
| Water | 660 | 8.1875 → 9.4375 | 5.5 → 5.0625 | 10 → 8 |
| Water | 3480 | 1.5 → 5.8125 | 3.6875 → 3.875 | 7 → 8 |
| Magma | 0 | 0 → 0 | 0 → 0 | 0 → 0 |
| Magma | 90 | .75 → .75 | .9375 → .9375 | 30 → 30 |
| Magma | 180 | .75 → .75 | 1.25 → 1.25 | 32 → 32 |
| Magma | 360 | .75 → .375 | 1.1875 → 1.25 | 30 → 30 |
| Magma | 660 | 6.5625 → 7.875 | 16 → 25.3125 | 26 → 27 |
| Magma | 3480 | 16.75 → 23.75 | 5.9375 → 7.0625 | 20 → 24 |

At 3480, water thin particle neighborhoods rise 70 → 95 and magma
33 → 34. Magma chain count falls 40 → 37 while membership remains
265 and the longest chain grows. These results reject the combined law;
they do not independently attribute the regression to its compressed lobe.
[Full metrics](impact.csv) · [snapshot hashes](hashes.csv) · [test excerpt](impact.log).
Sand, clay and snow are byte-identical across all 18 comparisons. Both
liquid seeds match. All A hashes were checked against `distribution.sha256`.

## Mechanism

The [Linux stager](stage.py) adds a solver-owned 16-byte site per row
(196,608 bytes for 12,288 rows). Sparse discovery already builds a
permutation over 6×6 buckets. Stage zero reads positions before integration
and freezes each site's position, property row and eligible degree. The
final gather reads this snapshot after the existing dispatch barrier, not
mutable peer rows. Both walks visit all overlapping buckets and all their
rows regardless of occupancy. No additional dispatch or readback.

Only quarter-area liquid rows with the same explicit property index pair.
Both ends need neighbors in four disjoint axial cones. This rejects isolated
particles, straight one-dimensional chains and locally one-sided edges;
it is directional and cannot certify arbitrary free-surface topology.
We shortened the suggested one-cell cutoff to 0.56418 cell, just inside
the diameter of a quarter-area disk. The rule acts preventively on overlapping
cores, never by attracting two disjoint cores across an unobserved gap.
This also limits its ability to affect already separated sheets.

The signed parabolas vanish at coincidence, 0.5-cell rest pitch and
cutoff. The compressed branch peaks at −0.25, the tensile branch at
+1 near 0.532 cell. A pair's mass-weighted shift is limited to 0.001
times the smaller mass (capped at 1) divided by the greater endpoint
degree. Summing that bound and dividing by the receiving mass gives at
most 0.001 cell per substep before contact. Truncating components toward
zero at 2²⁴ units gives opposite integer contributions and an order-independent
sum with ample signed headroom. The position leg goes through the existing
contact integrator. Constraints can break pair cancellation. No change
to carried PIC velocity, trace, skew, limiter or redistribution arithmetic.

## Basis and limits

- [Akinci, Akinci & Teschner (2013)](https://cg.informatik.uni-freiburg.de/publications/2013_SIGGRAPHASIA_surfaceTensionAdhesion.pdf):
  compact cohesion with short-range repulsion. The signed, gated position
  correction here is an adaptation, not their complete SPH force.
- [Monaghan (2000)](https://doi.org/10.1006/jcph.2000.6439): artificial
  stress addresses tensile clumping. The rest-pitch lobes above are an
  experiment, not a formula or stability guarantee from that paper.
- [Chen et al., including Hyde (2021)](https://arxiv.org/abs/2101.12408),
  *A Momentum-Conserving Implicit Material Point Method for Surface Energies
  with Spatial Gradients*: a surface-energy discretization with resampling
  and implicit coupling. It would require explicit interface treatment and
  a different solve. The frozen port was feasible and bounded; the stop
  condition was a measured regression, so this fallback was not attempted.
- [Brackbill, Kothe & Zemach (1992)](https://doi.org/10.1016/0021-9991(92)90240-Y)
  depends on interface smoothing for curvature. [Becker & Teschner (2007)](https://doi.org/10.2312/SCA/SCA07/209-217)
  use pair attraction rather than CSF curvature. Neither smoothing-derived
  curvature nor attraction alone provides the requested bounded symmetric
  correction with protection against clumping.

## Reproduction and stopping boundary

From `main` at `fb816633` plus the current accepted simulation and existing
Clang Dev runtime, set `A` to the archived accepted headless snapshot directory.

```bash
e=docs/superpowers/evidence/2026-12-12-live-repro/checkpoint2/cohesion
b="$HOME/.cache/ppr-bonds-app"
python3 "$e/stage.py" "$b" engine.tests.app
supp="$PWD/cmake/sanitizers/nvidia.lsan.supp"
(cd "$b" && env LD_PRELOAD=libX11.so.6 VK_LOADER_DISABLE_DYNAMIC_LIBRARY_UNLOADING=1 \
  UBSAN_OPTIONS=halt_on_error=1 LSAN_OPTIONS="suppressions=$supp" PPR_PACHINKO_OUTPUT="$b" \
  ./engine.tests.app --run-test app/matter_gpu/liquid_pachinko_impact --watchdog-timeout 0)
ctest --test-dir "$b" -R '^engine.tests.app.particle_pachinko_gpu$' --no-tests=error -V
python3 -B "$e/audit.py" "$A" "$b"
```

The five-basin evidence run passed (89.76 s), as did the focused CTest
(8.23 s). These are elapsed test times, not GPU timings. Staged C++ format
fix/check and semantic checks returned 0/0/0. Linux Vulkan only.
Stopped at the no-growth failure. Fork, calibration, material/pool,
adapter, contact, schedule, constitutive, pressure, the four-story protected
cavity and Nsight Systems were **not run on B**. No prior results are
credited to this candidate. No hardware counters measured; those require
separate Nsight Compute or Vulkan graphics profiling.
