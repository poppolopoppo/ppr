# Checkpoint 2 — continuous particle core trial

**Reject B. Visual acceptance remains open.** The conservative field
increased body area, but every small enclosed zero-alpha gap survived.
Widening beyond proven support is **BLOCKED**: this evidence cannot
distinguish material between disjoint cores from genuine air there.
The simulation and default renderer remain unchanged.

## Exact-tick results

All 18 matched A/B pairs have byte-identical packed rows, conics, raw
labels, raw and filtered densities, and aligned field coordinates and
phases. B changes the continuous reconstruction of the deficient field,
not the stored density. [Per-mode and material results](stage.csv) ·
[coordinate-level changes](delta.csv) · [individual gaps](gaps.csv.gz).

Numbers below are **quarter-samples** in enclosed four-connected components
of size 1–4, not counts of screen pixels or distinct holes. Pin = zero
body area, leak = zero alpha after marker and visibility. Leak counts
and coordinates are identical in A and B. Each image contains all three
pixel scales, A, B and amplified coverage difference.

| Tick | MSAA | P1 pin A/B | P2 pin A/B | P3 pin A/B | Leak P1/P2/P3, both |
|---|---|---:|---:|---:|---:|
| 180 | [4×](P123-180-4x.png) | 380/387 | 62/86 | 39/50 | 311/6/2 |
| 660 | [4×](P123-660-4x.png) | 514/514 | 47/97 | 27/27 | 420/3/4 |
| 3480 | [4×](P123-3480-4x.png) | 448/454 | 76/118 | 40/43 | 331/0/1 |
| 180 | [1×](P123-180-1x.png) | 464/464 | 380/387 | 94/142 | 459/311/12 |
| 660 | [1×](P123-660-1x.png) | 576/576 | 514/514 | 143/173 | 581/420/10 |
| 3480 | [1×](P123-3480-1x.png) | 647/647 | 448/454 | 127/146 | 647/332/2 |

| First absence | Body pins A/B | Leaks A/B |
|---|---:|---:|
| No matching label | 32/32 | 41/41 |
| Raw quarter below threshold | 4,985/5,238 | 3,790/3,790 |
| Filtering | 9/9 | 3/3 |
| Clip, shares, reconstruction, shade | 0/0 | 0/0 |
| Depth | 0/0 | 18/18 |
| Total | 5,026/5,279 | 3,852/3,852 |

12,529 quarters gained >1e−5 area, none lost that much. Sand gained
11,984, water 22, magma 9, clay 368, snow 146. B gave positive area to
1,063 previously empty quarters. It reached 147 of the original pins
(31 reached ≥99% area); shrinking or cutting larger open regions put
400 other samples into the small enclosed category. This explains the
net increase without any removal of body support. Marker rescues in
the respective pin sets were 2,768/3,013. Only four new positive-alpha
quarters appeared, all P1 1× at 180, outside the enclosed leak set.
Fixed-area Hable losses remained 2/196,432 in each variant; 21,479
visible quarters used the fallback stencil per side. The HDR panels
show no convincing improvement to the sand strands or liquid openings.

The known open water wake at (184,72), 3×3 cells, had **zero** body
or marker hits in 1,954 quarters per side, 3,908 total. [13/13 gates
passed](gates.log) on the candidate shader copies in 1,369.59 s, including
336 coverage records with zero `cross_gt_none`. Linux Vulkan only.
[Combined patch](../../final.diff) verified against fb816633 in a
temporary index; it retains the previous five simulation patch entries.

## Design and scope

Option C, a conservative version of a constrained implicit surface.
The [previous measurements](../interior.md) locate 4,985 of 5,026 small
body gaps at insufficient raw density. The previous witness search missed
sand even when exhaustive. Instead of asking whether a row is surrounded
or diffusing density through air, ask which parts of an undersampled
footprint are **already inside an existing particle**.

The continuous field is the union (max) of the intersections (min) of
each owner's normalized kernel superlevel set and its midplane geometry.
Use it only in the band of bilinear cells with some nonzero density,
at least one corner at or below threshold, four positive same-material
owners and at least two distinct rows. Reject gas and inconsistent owners.
For each of four subdivisions of the quarter, require all four corners
inside **one and the same** owner. A witness from a different owner per
corner would incorrectly span air. The disk, conic rounded square and
kernel superlevel sets are convex. With positive ray intersections on
the common plane, the full subrectangle therefore lies inside that owner.
The proof is local: no membership is assigned between particles lacking
this evidence. It does not certify the topology of unsampled voids.

`core.slang` (one folder up) unprojects nine shared points using the
scene phase. It takes the minimum of normalized geometric clearance
and normalized density excess, then the minimum over corners and maximum
over owners. A smoothstep from 0.0001 to 0.1 fades the lower bound in
from the interior. This keeps the original liquid disk, solid rounded
square, conic, determinant and threshold. `core_trial.py` integrates
the result within the existing 4×4 contour quadrature. Each subcell
interpolates both area and marker overlap toward the fully covered
integral by the same amount. Marker selection, opaque visibility,
attributes, lighting, history and Hable still use production code.
No new targets, spatial lists, simulation data or shading passes.
The worst case adds nine unprojections and 36 point tests per eligible
quarter. The discrete owner choice can still change with camera motion.

The default game is untouched. A uses the phase-matched baseline from
the prior round. B runs with the same instrumented executable and
changes only copies of `grid_tiles.slang` and `grid_particle_density.slang`.
The 1× path averages four quarters into a direct output; only the 4×
path runs Hable. See the [record definitions](../interior.md#data-dictionary).

## GPU evidence

Linux Vulkan, RTX 2080, ordinary release binary **without** diagnostic
instrumentation. Two separate 1920×720 P1 runs, request 180, identical
GPU matter hash prefix `7e0b9a6d4dd10b`. One trace per side. Nsight
Systems individual Vulkan workloads with debug annotations, full-trace
label ranges, [SQL and rows](../core-nsys.json).

| Range | A count | B count | A median / p95 µs | B median / p95 µs |
|---|---:|---:|---:|---:|
| Selection | 832 | 831 | 54.80 / 76.54 | 54.88 / 73.79 |
| Accumulation | 832 | 831 | 74.02 / 95.63 | 73.76 / 92.64 |
| Composite | 337 | 323 | 950.27 / 1055.51 | 1296.64 / 1414.19 |
| Scene.Particles | 832 | 831 | 963.25 / 3967.01 | 1312.16 / 4270.65 |
| Hable.Resolve | 167 | 164 | 2896.26 / 2937.72 | 2895.38 / 2937.93 |

The observed composite median rose 346.37 µs (36%). Counts differ and
labels nest; do not sum them or treat this as a paired frame benchmark.
Both `nsight_compute_handoff` reports lack `CUPTI_ACTIVITY_KIND_KERNEL`.
No hardware-counter, occupancy or stall attribution. Such claims need
separate Nsight Compute evidence for CUDA or graphics shader profiling
for Vulkan.

## Reproduction

From `main` fb816633 plus the accepted live repro and matching release
game and Dev test builds. Use fresh scratch directories. Staging and
analysis use Python 3, NumPy and Pillow. `$NSYS` is the installed CLI.

```bash
e=docs/superpowers/evidence/2026-12-12-live-repro/checkpoint2/rendering
scratch=/tmp/opencode
python3 "$e/stage_surface.py" "$scratch/stage5"
python3 "$e/core_trial.py" "$scratch/stage5" "$scratch/core-c"
python3 "$e/core_trial.py" out/build/clang-rel/game "$scratch/core-a-profile" --baseline
python3 "$e/core_trial.py" out/build/clang-rel/game "$scratch/core-c-profile"
python3 "$e/run_surface.py" "$scratch/core-replay" "$scratch/stage5" "$scratch/core-c"
python3 "$e/candidate_gates.py" "$scratch/core-tests" "$scratch/core-c-profile" --core
for side in a c; do
  d="$scratch/core-$side-profile"
  "$NSYS" profile --sample=none --cpuctxsw=none --trace=vulkan,vulkan-annotations \
    --vulkan-gpu-workload=individual --output="$d/timing" "$d/app.game" \
    --display.width 1920 --display.height 720 --worldgen-profile lighting_lab_repro \
    --pixel-scale 1 --repro-ticks 180 --capture-frame "$d/timing.png" \
    --no-focus-throttle --auto-exit 90
done
cd "$e/core"
python3 -B ../core_report.py 180:/tmp/opencode/stage5:/tmp/opencode/core-c \
  660:/tmp/opencode/fixed660:/tmp/opencode/core-c-660 \
  3480:/tmp/opencode/fixed3480:/tmp/opencode/core-c-3480
```

The last command uses original captures. For the replay substitute
`T:/tmp/opencode/core-replay/AT:/tmp/opencode/core-replay/BT` for each
pair. Original B used the same `app.game` flags as `run_surface.py`
with 120 s auto-exit for 180 and 360 s for 660/3480. Profile analysis
used `report-context`, `activity_summary`, `nsight_compute_handoff`
and `report-query` for the label-specific aggregation.
