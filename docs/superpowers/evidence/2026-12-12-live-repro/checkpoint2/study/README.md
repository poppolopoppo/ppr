# Current-map acceptance and radius study

**Later user verdict:** L and C are critical water-character regressions.
O replaces C as the acceptance reference. See the [character gate](../character/README.md).
C below is the historical paired rendering control.

**Neither earns full acceptance.** Keep C as the comparison state. The limiter
removes the original water impact pocket, but C misses the water void target,
and magma retains two conspicuous cavities. Redistribution does not improve
the largest rendered magma opening over L in this dataset. Doubling support
can close genuine air. No production changes or volume-field changes.

[Resolved scene crops](scene.png) · [Coverage witnesses](witnesses.png) ·
[Per-mode summary](summary.csv) · [Control samples](witness.csv).
The scene crops use the same `RGB/(1+RGB)` and gamma 1/2.2 display
transform, not the game's final tone mapper. The red boxes mark the tested
samples on the separate alpha crops. Material, time and scale are separate
in the CSVs. `full` and `sweep` overlap; never add them. `paired.csv`
tracks the original C gap coordinates even if the new component merges,
splits or opens to the exterior. `closed` requires zero residual samples.

## A — one map, three solver states

Linux Vulkan, `fb816633` plus the uncommitted lab/repro changes. Only the
52/40/28/16 bed, spawn +62, lamp +84. `WorldGen.LightingLab.cpp` SHA-256
`1b95c949af6de9085076aaf74009f2a298b1c6a12e15c1428ce4b942f7427ca8`.
O uses both original solver shaders from the base. L disables redistribution
in the current solver, C has the limiter and redistribution. All three use
the same current scene, K5 and eight substeps. No pooling with earlier beds.

Ticks 0, 30, 45, 60, **89–91**, 120, **178–182**, 240, 300, **359–361**,
480, 660, 3480. These are exact independent runs from the seed, with three
consecutive windows, not a continuous movie. The pause lock also covers
startup; 999999 is the isolated launcher's tick-zero sentinel. Samples
at 1920×720, focus (320,72), vertical span 220, modes 0–2 P1/P2/P3 4×
phase 3, 3–5 P1/P2/P3 1× phase 0. A mode uses its own guarded projection.
Revision 1 throughout. `state.csv` in each variant hashes frozen simulation,
packed rows, draw conics, orientation history, camera with revision, native
samples and resolved HDR. Raw `TAGtick/` directories are retained in the
study workspace, not embedded in the patch. All six modes share one pause.
The audit checks moving positions against the snapshot after excluding the
two gas ranges. Across solvers the trajectories intentionally differ;
across renderers the complete snapshot, rows, conics and history must match C.
O/L/C start byte-identical. Across all 21 states packed sand, clay, snow
and gas agree exactly between solvers; L/C water is also byte-identical.

### Simulation versus selection criteria

Recompute 8-connected half-pitch occupancy at radius 0.375 cell, including
four quarter-cell phases for area. Terrain is empty in this historical
probe. Detached is occupied minus largest connected component, **not** a
count of detached particles. Apply the 50 selection limit rather than
the focused test's weaker 228 ceiling. These are current-map diagnostics,
not reruns of that test's other fixture.

| Water, 180 | Occupied | Detached | Void single / four-phase (cells²) | Largest 178–182 (cells²) |
|---|---:|---:|---:|---:|
| O | 2894 | 442 | 133.25 / 132 | 92.75 |
| L | 2941 | 0 | 31.75 / 28.9375 | 1 |
| C | 2941 | 0 | 31.75 / 28.9375 | 1 |

Both L and C clear 2795 occupied, 50 detached and 3.75 peak, but exceed
20 cells² in **both** void readings. Magma at 180: O 2.5/3.9375, L 4/4.6875,
C 3.5/4.9375. The old bridge column exclusion is specific to another
layout. Do not infer success from the old test or a single tick.

### Attribution

Use the synchronized scene's visible particle alpha **before resolve**,
including minimum-presence markers. Four-connected enclosed zeros with >4
quarter samples are large; 1–4 are small. A 1× quarter is not an independent
display pixel. Counts are component observations, not unique tracked objects.
`openings.csv` gives every large liquid component by tick, mode, basin, ID,
bounding origin, area, span and two separate partitions. `stages.csv` gives
the small/large breakdown and independent fixed-resolve loss (repeated by
size, count once). No P1 fixed-route losses in A; one P2 sample each in
O (water 90) and C (magma 660).

1. **Renderer first:** no matching material in the four selected taps,
   else measured depth rejection, else quarter bilinear maximum at/below
   theta, else other. This answers where the pipeline ran out of support.
2. **Geometry first:** invert the captured row-vector projection at slab
   centre z=0.25 m, with the recorded cell and quadrant. Mask authored
   terrain; test the nearest same-liquid centre within 0.375 cell. Separate
   terrain and unsupported air before counting label misses, visibility
   and density on supported sites. `supported_core` repeats the support
   check at the smaller physical disk radius. A zero outside support is
   physical empty space under this probe, **not proof that the simulation
   ought to leave it empty**. Visibility includes occlusion along projected
   terrain edges. Do not infer a shader bug from the raw absent-label count.

P1 4×, all 21 states; counts after the first two columns are samples.

| State | Large / max cells² | Raw absent / depth / density | Terrain | Air | Supported label / visibility / density |
|---|---:|---:|---:|---:|---:|
| O water | 83 / 431.36 | 46587 / 762 / 3042 | 2447 | 47817 | 0 / 127 / 0 |
| L water | 50 / 202.20 | 20705 / 815 / 985 | 2780 | 19590 | 0 / 135 / 0 |
| C water | 50 / 202.20 | 20705 / 815 / 985 | 2780 | 19590 | 0 / 135 / 0 |
| O magma | 22 / 92.74 | 6190 / 746 / 316 | 1616 | 5592 | 0 / 44 / 0 |
| L magma | 22 / 61.36 | 6289 / 773 / 383 | 1615 | 5770 | 0 / 60 / 0 |
| C magma | 23 / 111.81 | 7294 / 859 / 466 | 1843 | 6716 | 0 / 60 / 0 |

For C, raw absent labels are 27,999/31,124 (90.0%); only 195/31,124
sites have non-terrain liquid support, all visibility losses. Every
supported P1 4× large-gap sample in O/L/C had a positive depth rejection
and lay within one cell of terrain ([spatial check](depth.csv)). Small liquid
gaps: 327/352 samples density-limited. The earlier 79%/13% attribution
and sand-heavy pooled count are not current-map denominators. Across six
modes, C large counts are 73/29/56/342/73/28; no supported large-site
label or density loss in A. P1 remains primary.

The narrower **long thin** subset (span ≥3 cells and area/span ≤1 cell)
is different again. P1 4× O has five water observations at 240, 359,
360 (two), 361. All 188 sites are unsupported air, 69 without labels
and 119 below density. L and C have no water instances and each has one
magma instance at 480. C component 9 at (959,564) spans 4.29 cells:
19 unsupported sites, 8 absent and 11 below threshold. A thin shape alone
is not a defect flag; even a narrow intentional channel can satisfy it.

**Positive and negative checks.** To identify simulation separations, require
an independently enclosed 8-connected physical void intersecting a large
scene gap, remove sites within one cell of terrain and require a connected
remainder >4 cells². O water fires at every tick 178–182 (180: component 5,
origin 515,561, 711 sites); L/C do not. O magma fires once per tick 359–361;
L/C twice per tick (C360: 466 and 465 sites). These are visible witnesses,
not a human-labelled truth set. A large legitimate trapped pocket can still
look like a defect. The detector also reports supported losses away from
terrain. No negative-control site was flagged. The geometry and exclusions
are shared with the controls, so this is a specificity check, not an
independent estimate of precision.

Controls use previously uncovered body **and** marker sites with >0.5-cell
centre clearance. Exterior channels require distinct occupied regions on
opposite sides, small trapped pockets use 0.5–4 cells² on the sample grid,
and wall/splitter sites lie within one cell of terrain. The entire 3×3
wake at (184,78) is checked without a baseline mask. C across all modes:
981 stream, 937 pocket, 1906 wall, 11274 splitter and 13419 wake probes.
All A wakes open; minimum centre-to-square distance 4.939 cells. The old
(184,72) square intersects the revised splitter; O covers 133 samples there,
L/C zero. Do not substitute this square for the open wake.

## B — doubled rendered radius on C

[Injection](radius.py): double both phase supports, optical radius up to
the slab half-depth, marker reference radius and cull margin. Preserve
the liquid conic and solid rounded-square kernels, divide the accumulated
weight by four to conserve the kernel integral, keep the production
post-filter. Physical radii, simulation and packed rows stay fixed.
R0 means **2× at the original 5/28 threshold**. R35, R50 and R65 use
0.35, 0.50 and 0.65. Choose the retune by smallest absolute liquid
footprint change on 0/180/360/660, not by minimum hole count. R35 wins
that narrow comparison, not acceptance. R0 and R35 also get the full series.

P1 4× sweep, four ticks. Water + magma only for holes and boundary.
Area is summed particle alpha divided by squared samples/cell; boundary
is the axis-aligned length of adjacent zero/nonzero transitions, not a
smooth perimeter. Solids are reported separately for phase sensitivity.

| Variant | Small / large | Largest cells² | Liquid area | Boundary | Solid area | New stream / pocket / wall / bar hits |
|---|---:|---:|---:|---:|---:|---:|
| C | 61 / 22 | 195.90 | 6670.88 | 2837.21 | 7035.87 | 0 / 0 / 0 / 0 |
| R0 | 23 / 15 | 192.99 | 6937.69 | 2950.63 | 7662.37 | 4 / 1 / 12 / 33 |
| R35 | 62 / 26 | 197.03 | 6611.95 | 3119.83 | 6261.11 | 0 / 1 / 3 / 5 |
| R50 | 63 / 28 | 197.22 | 6477.52 | 3165.20 | 5890.06 | 0 / 0 / 3 / 0 |
| R65 | 71 / 28 | 197.22 | 6385.94 | 3179.30 | 5773.39 | 0 / 0 / 3 / 0 |

**Hard failures.** At magma 180, row 433, columns 907–908, R0 takes
two adjacent zero-alpha stream samples to 0.185 and 0.39. The flanks
belong to distinct components even on the independent 0.75-cell particle
graph. R35 preserves this channel but at water 360, (553,604), a previously
empty floor-adjacent pocket becomes 0.487 alpha (R0: 1). Its centre is
(195.397,35.054), 0.7775 cell from the nearest particle. This is a
floor-bounded pocket on the sample grid, not a verified free bubble.
At (241.376,34.135) R35 adds 0.971 alpha beside the floor, and at
(313.103,62.948) it adds 0.100 alpha beside the magma splitter at 660.
Control hits count body **or** visible coverage; they need not all be
visible bridges. R35 changes liquid area by −0.88% but increases boundary
by 10% and drops solid area by 11%. Keeping separate kernels does not
preserve the appearance of sparse sand.

### Full 21-tick matched comparison

| P1 4× liquid | Small / large | Largest water / magma (cells²) | Original gaps closed | Original sites still empty | Alpha area | Boundary |
|---|---:|---:|---:|---:|---:|---:|
| C | 222 / 73 | 202.20 / 111.81 | — | 31124 | 34809.20 | 14022.38 |
| R0 | 88 / 52 | 200.13 / 110.87 | 6/73 | 30374 | 36014.22 | 14553.29 |
| R35 | 221 / 82 | 203.42 / 112.47 | 0/73 | 30940 | 34445.77 | 15135.08 |

R0's six closures had only five or six samples each. A smaller component
count does not mean 21 original holes closed. The largest water gap
retains 2127/2152 sites in R0 and 2146/2152 in R35. R35 adds coverage
at 3 stream, 17 pocket, 17 wall and 50 splitter control sites on P1 4×.
Neither variant covers the protected wake in any mode.

`controls.py` checks local clearance maxima independently at 0.02-cell
spacing, eight-connected exterior, 0.375-cell disks, rejecting pockets
touching the patch boundary. Both confirmed small trapped bubbles lose
their empty centre: water 300 at (199.995,36.893), area 2.7692 cells²,
alpha C/R0/R35 = 0/1/0.63170; magma 3480 at (279.998,38.426), area
2.4164 cells², alpha 0/1/1. This is a centre hit, not a claim that the
entire pocket vanished. **Reject both doubled-support settings.**

First captures R35/178 and R0/3480 had matching simulation rows but
different orientation history and conics. They were moved aside as
`excluded-R35178` and `excluded-R03480` before rerunning with `TICKS=178`
and `TICKS=3480` respectively. The final state checks pass on all 300
radius mode captures against C. On replay quarantine any mismatched state
and recapture it; never drop the conic or history check.

### Cost

[Nsight Systems](nsys.json), one uninstrumented release run per variant,
P1 through tick 180; the 12,288 final moving rows match the C capture
byte-for-byte. Vulkan label medians in µs (p95 in parentheses):

| Range | C | R0 | R35 |
|---|---:|---:|---:|
| Selection | 55.49 (64.67) | 94.53 (114.74) | 94.59 (114.14) |
| Accumulation | 71.52 (83.29) | 122.37 (143.57) | 123.14 (143.79) |
| Marker | 18.05 (20.42) | 26.74 (30.18) | 26.79 (30.23) |
| Composite | 995.05 (1081.43) | 943.53 (1023.29) | 935.93 (1025.61) |
| Scene.Particles | 1005.81 (4017.79) | 951.43 (4011.16) | 939.33 (3964.34) |

Different nested label populations (selection 924/943/932; composite
365/355/366). Do not sum, infer exclusive frame time or claim a speedup.
No new render resource or dispatch. `nsight_compute_handoff` lacked
`CUPTI_ACTIVITY_KIND_KERNEL` on all three reports. Hardware-counter
causes unverified; separate Vulkan graphics profiling or Nsight Compute
for CUDA required. No Windows measurements.

### Reproduction

Use the current lab edits and matching `clang-rel` Ninja build, Linux,
NumPy, Pillow and SciPy. A fresh `$s` should have space for about 80 GiB
of raw readbacks. Run from the checkout root, with the live game closed.
`capture.py` records the exact launch arguments, `stage_surface.py --study`
the diagnostic host edits and `volume_profile.py` the release capture flags.

```bash
e=docs/superpowers/evidence/2026-12-12-live-repro/checkpoint2
s="$HOME/.cache/ppr-study"
b="$HOME/.cache/current-lock"
python3 "$e/rendering/stage_surface.py" "$b" --study
python3 -B "$e/study/capture.py" "$b" "$s" O L C
TICKS=0,180,360,660 python3 -B "$e/study/capture.py" "$b" "$s" R0 R35 R50 R65
python3 -B "$e/study/capture.py" "$b" "$s" R0 R35
for tag in O L C R0 R35 R50 R65; do
  python3 -B "$e/study/audit.py" "$s" "$tag"
done
python3 -B "$e/study/controls.py" "$s"
python3 -B "$e/study/report.py" "$s"
for tag in C R0 R35; do
  python3 "$e/rendering/core_trial.py" out/build/clang-rel/game "$s/perf-$tag" --baseline
  if [ "$tag" != C ]; then python3 "$e/study/radius.py" "$s/perf-$tag" "$tag"; fi
done
python3 "$e/rendering/volume_profile.py" "$NSYS" "$s/perf-C" "$s/perf-R0" "$s/perf-R35"
for tag in C R0 R35; do
  rep="$s/perf-$tag/volume.nsys-rep"
  "$NSYS_PY" "$SKILL/scripts/nsys_skill_cli.py" report-context --report "$rep"
  "$NSYS_PY" "$SKILL/scripts/nsys_skill_cli.py" report-fact --type activity_summary --report "$rep"
  "$NSYS_PY" "$SKILL/scripts/nsys_skill_cli.py" report-fact --type nsight_compute_handoff --report "$rep"
  "$NSYS_PY" "$SKILL/scripts/nsys_skill_cli.py" report-query --report "$rep" \
    --sql "$(python3 -c 'import json,sys; print(json.load(open(sys.argv[1]))["C"]["sql"])' "$e/study/nsys.json")"
done
```
