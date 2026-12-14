# Checkpoint 2 — solver volume as contour evidence

**Follow-up:** [2× and 4× resolution sweep — both rejected](sweep.md).

**Verdict: partial improvement, keep B opt-in.** P1 4× small visible
gap samples fell from 1,062 to 922 (−13.2%). P2 and P3 4× did not
recover any new visible samples. The main openings remain visible.
The [combined patch](../../final.diff) keeps the five existing simulation
entries and includes the opt-in experiment sources. No default-path change.

**Validation:** [13/13 rendering and coverage gates passed](gates.log)
in 1,394.43 s on Linux Vulkan. All 336 coverage records had
`cross_gt_none=0`. Both test runtimes used the same `grid_tiles.slang`
as the uninstrumented candidate. Windows/D3D12 was not tested.

## Exact-tick results and images

Four-story `lighting_lab_repro`, 60-cell drop, centred splitters at
46/34, staggered at 22/10 and 16-cell lamps. All 18 pairs matched
12,416 packed rows, conics, raw labels, raw and filtered densities,
field coordinates and phases. A mismatched 3480 zoom was excluded;
the diagnostic restores lab framing once at pause. The accepted
recapture matched at all six scales/modes. [180 material records](stage.csv)
· [original gap coordinates and causes](gaps.csv.gz) · [coverage](delta.csv)
· [new visibility by prior location](visible.csv).

Counts are quarter-samples in enclosed four-connected components of
size 1–4, not distinct holes. Pin = zero body; leak = zero particle
alpha after visibility, before resolve. Entries are A/B or a single
unchanged count. Each linked sheet shows P1/P2/P3, A and B scene HDR
with common display mapping, then amplified body gains in green and
new visibility in blue. The panels show edge changes particularly on
sand and around liquid streams, not wholesale closure of the gaps.

| Tick | Images | Pin P1 | Pin P2 | Pin P3 | Leak P1 | Leak P2 | Leak P3 |
|---|---|---:|---:|---:|---:|---:|---:|
| 180 | [4×](P123-180-4x.png) | 380/321 | 62/56 | 39/37 | 311/270 | 6 | 2 |
| 660 | [4×](P123-660-4x.png) | 514/425 | 47/52 | 27/29 | 420/347 | 3 | 4 |
| 3480 | [4×](P123-3480-4x.png) | 448/373 | 76/74 | 40/38 | 331/305 | 0 | 1 |
| 180 | [1×](P123-180-1x.png) | 464/392 | 380/321 | 94/84 | 459/389 | 311/270 | 12 |
| 660 | [1×](P123-660-1x.png) | 576/525 | 514/425 | 143 | 581/527 | 420/347 | 10 |
| 3480 | [1×](P123-3480-1x.png) | 647/437 | 448/372 | 127/118 | 647/426 | 332/306 | 2 |

| First absence | Pins A/B | Leaks A/B |
|---|---:|---:|
| No matching label | 32/156 | 41/150 |
| Raw density | 4,985/4,058 | 3,790/3,055 |
| Filter | 9/8 | 3/4 |
| Contour, shares, reconstruction, shading | 0 | 0 |
| Depth | 0 | 18 |
| Total | 5,026/4,222 | 3,852/3,227 |

| Material | Pins A/B | Leaks A/B |
|---|---:|---:|
| Sand | 4,367/3,715 | 3,175/2,714 |
| Water | 300/251 | 307/254 |
| Magma | 254/215 | 253/211 |
| Clay | 61/15 | 72/18 |
| Snow | 44/26 | 45/30 |

149,415 quarters gained body area above 1e−5; none lost that much.
21,344 became body-positive and 15,333 became visible, with no
positive-to-zero alpha transitions. B covered 1,900 original pins
(1,072 at ≥99% area) and 1,483 original leaks. Shrinking or partitioning
larger regions brought 1,096 other pins and 858 other leaks into the
small category. This also explains the higher missing-label count:
the label textures themselves were bit-identical. Marker rescues
within the respective pin sets were 2,768/2,411. Fixed-area Hable
losses were 2/196,432 and 1/196,908; 21,479/21,489 visible quarters
used the contact fallback without separable alpha. 1× bypasses Hable.

**Air control:** the 3×3 wake at (184,72) had zero hits across
1,954 quarters per side. Of the 486 newly visible 4× quarters, 173
were original small leaks, 104 larger enclosed gaps and 209 outside
the original enclosed masks. The latter can include free surfaces.
All-size enclosed zero-alpha counts fell 14,217 → 13,940 at P1 4×
but rose 76,853 → 77,388 across all modes, driven by P1 1× enclosing
more space. These counts include genuine voids. The evidence supports
a local improvement, not general air preservation or visual acceptance.

## GPU cost

Linux Vulkan, RTX 2080, release game without capture instrumentation,
1920×720 P1, tick 180, byte-identical `.pprbasin` files. One Nsight
Systems trace per side; [bounded query and rows](nsys.json).

| Vulkan range | A/B observations | A median / p95 µs | B median / p95 µs |
|---|---:|---:|---:|
| Volume.Publish | 0/48 | — | 125.94 / 325.65 |
| Selection | 802/783 | 55.14 / 67.35 | 55.17 / 70.45 |
| Accumulation | 802/783 | 74.69 / 88.96 | 74.31 / 90.36 |
| Composite | 341/294 | 967.04 / 1056.26 | 974.00 / 1078.93 |
| Scene.Particles | 802/783 | 978.15 / 4770.75 | 986.05 / 4995.88 |
| Hable.Resolve | 150/159 | 3728.02 / 5514.56 | 3765.10 / 5470.97 |

These are observed label ranges, not exclusive times. Labels nest
and counts differ; 48 observed publication ranges do not represent
180 independent tick measurements. Do not sum medians or infer a frame
budget guarantee. Nsight Systems `nsight_compute_handoff` reported
no `CUPTI_ACTIVITY_KIND_KERNEL` on both traces. Hardware counters need
Nsight Compute for CUDA or graphics shader profiling for Vulkan.

## What B publishes

The last fused stage already scatters `updated.volume * weight` for
every material into word 3 when `useGridVolumeForLiquid` is enabled.
Word 2 is mass; using it would bias the contour toward heavy materials.
`s_src` itself is workgroup memory. The persistent equivalent is the
last destination's sparse page directory and payload. The host knows
the actual side and generation after the stage loop. No parity guess.
The scatter uses the substep's **pre-integration** quadratic weights;
this is the actual solver field, not a resplat of the final positions.

The isolated [stager](../volume_trial.py) snapshots that pair after
the final substep once per simulated tick. Two GPU buffer copies and a
40-byte header upload share the existing tick encoder and fence. The
snapshot occupies a reserved suffix on each of the two device hot-row
buffers. Particle stride, live row count and numerical copies stay the
same. Publishing swaps the buffer, so the snapshot follows its rows and
the solver can reuse its scratch pages. No new dispatch or CPU readback.
The synchronous evidence recorder is absent from both timing binaries.

The lab has 1,024² world cells, 1,031² padded nodes at **1/3 m**,
origin 3, node centres at half offsets. Each of the 129² directory
entries uses eight bytes (generation, slot); each 8² page uses 1,024
bytes (four 32-bit words per node). At 12,288 moving particles the
page capacity reaches the directory bound. Each tick copies 133,128 +
17,040,384 bytes, including unused capacity. With header and alignment
the two snapshots add **34,347,168 bytes (32.76 MiB)** of GPU storage.
The diagnostic caps each expanded buffer at 128 MiB. Initial construction
also stages a padded CPU upload. This is a bounded compatibility experiment,
not a bandwidth-efficient compressed field.

`engine.app` sees a byte-addressed scalar view, with no matter imports.
The staged buffer label identifies the optional layout. A mismatched
packed owner, stale epoch, absent field or disabled volume uses the
original contour. Missing pages, wrong generations, out-of-range slots
and out-of-bounds nodes contribute zero. The [shader](../volume.slang)
unprojects the phase-correct bilinear cell centre onto the particle
midplane and bilinearly interpolates the four solver nodes after decoding
the fixed-point multiplier (10,000,000 here).

## Reconstruction rule

Only deficient cells with four positive, same-material label taps from
at least two distinct rows qualify. No new label or geometry. For
interpolated volume `V`, confidence `c = smoothstep(0.125, 0.5, V)`.
The contour receives `max(D, 2 θ c)` at its four taps. Thus no change
at or below 0.125, and the extra term alone crosses the original
`θ = 5/28` only above **0.3125**. This changes neither stored density
nor the kernel metrics. The existing clip, marker union, depth, shading
and reconstruction consume the result. The grid is aggregate, not a
per-material connectivity oracle. Quadratic scatter can extend across
subcell air and the cell-centre decision can change with scale. The
protected cavity tests a known void, not every possible thin separation.

## Replay

Use the existing release and Dev builds with the accepted lab and
simulation changes. Run from the checkout root in fresh directories.
`NSYS` names the installed Nsight Systems CLI.

```bash
e=docs/superpowers/evidence/2026-12-12-live-repro/checkpoint2/rendering
s=/tmp/opencode
python3 "$e/stage_surface.py" "$s/field-A"
python3 "$e/stage_surface.py" "$s/field-B"
python3 "$e/volume_trial.py" "$s/field-B" --capture
python3 "$e/run_surface.py" "$s/field-replay" "$s/field-A" "$s/field-B"
python3 "$e/core_trial.py" out/build/clang-rel/game "$s/profile-A" --baseline
python3 "$e/core_trial.py" out/build/clang-rel/game "$s/profile-B" --baseline
python3 "$e/volume_trial.py" "$s/profile-B"
python3 "$e/volume_profile.py" "$NSYS" "$s/profile-A" "$s/profile-B"
python3 -B "$e/candidate_gates.py" "$s/field-tests" "$s/profile-B" --volume
cd "$e/volume"
python3 -B ../core_report.py 180:$s/field-replay/A180:$s/field-replay/B180 \
  660:$s/field-replay/A660:$s/field-replay/B660 \
  3480:$s/field-replay/A3480:$s/field-replay/B3480
python3 -B ../volume_counts.py 180:$s/field-replay/A180:$s/field-replay/B180 \
  660:$s/field-replay/A660:$s/field-replay/B660 \
  3480:$s/field-replay/A3480:$s/field-replay/B3480
```

The original run reused the [prior exact baselines](../interior.md)
and their instrumented objects, replacing the solver and surface objects
for B. The replay builds those objects afresh. The 180/660 capture build preceded
the extra zero initialization for newly allocated append-only buffers;
the lab starts with a complete replacement and has no such append.
