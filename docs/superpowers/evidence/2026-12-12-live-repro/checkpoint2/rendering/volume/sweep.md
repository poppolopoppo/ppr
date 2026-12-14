# Checkpoint 2 — solver volume resolution sweep

**Reject 2× and 4×.** Neither closes the large separations. Production
P1 4× MSAA gets worse and composite time rises. Keep the [1× field](README.md)
as the experimental reference only. Simulation and default rendering are unchanged.

## Quality and cost

Small gaps count zero-alpha quarter-samples in enclosed four-connected
components of size 1–4, after visibility and before resolve. Counts sum
ticks 180, 660 and 3480. P1/P2/P3 are pixel scales, independent of MSAA.
GPU entries are median µs, P1 release Vulkan; memory is added GPU storage.

| Field | 4× MSAA P1/P2/P3 | 1× MSAA P1/P2/P3 | All | Publish | Composite | Scene.Particles | MiB |
|---|---:|---:|---:|---:|---:|---:|---:|
| 1× 1024² | 922/9/7 | 1342/923/24 | 3227 | 126.05 | 956.07 | 968.04 | 32.76 |
| 2× 2048² | 932/9/7 | 1302/933/24 | 3207 | 126.26 | 1023.67 | 1037.73 | 32.76 |
| 4× 4096² | 941/9/7 | 1246/942/24 | 3169 | 126.02 | 1043.94 | 1046.08 | 32.76 |

The pooled reductions (0.62% and 1.80%) come from debug P1 1× MSAA.
Production totals increase 938 → 948 → 957. All-size enclosed zero-alpha
samples increase 77,388 → 77,573 → 77,867. Relative to the 1× field,
2× gains 171 visible quarters and loses 932 across the full views;
4× gains 193 and loses 1,541. Body-only small gaps are 4,222/4,205/4,194.

| Material | Small visible samples 1× / 2× / 4× |
|---|---:|
| Sand | 2714 / 2720 / 2704 |
| Water | 254 / 240 / 224 |
| Magma | 211 / 201 / 193 |
| Clay | 18 / 15 / 15 |
| Snow | 30 / 31 / 33 |

## Do the large openings close?

No. [Matched P1 4× sand crops](largest.png) show original empty locations
in blue, newly visible ones in amber and particle alpha in grey. Largest
enclosed areas at this setting, measured anew for each field:

| Tick | 1× | 2× | 4× |
|---|---:|---:|---:|
| 180 | 2055 | 2053 | 2055 |
| 660 | 1002 | 1002 | 1003 |
| 3480 | 374 | 374 | 374 |

[Coordinate audit](openings.csv): of 29,574 samples in the largest
original component of each material/view, 29,566 remain empty for
each refinement. A thin separation here is an enclosed component
spanning at least three world cells with area divided by longest axis
span at most one cell. Of 71 such observations, **zero closed**.
2× splits one into pieces. All 154 samples in the six production
observations remain empty in both trials. These are geometric proxies;
they include genuine air and terrain and exclude open-ended channels.

## A/B images and checks

Each sheet shows the 1× field, refinement and amplified coverage difference
at P1, P2 and P3. Green adds area, red removes it, blue adds visibility.

| Tick | 2× vs 1× field | 4× vs 1× field |
|---|---|---|
| 180 | [4× MSAA](2x/P123-180-4x.png) · [1×](2x/P123-180-1x.png) | [4× MSAA](4x/P123-180-4x.png) · [1×](4x/P123-180-1x.png) |
| 660 | [4× MSAA](2x/P123-660-4x.png) · [1×](2x/P123-660-1x.png) | [4× MSAA](4x/P123-660-4x.png) · [1×](4x/P123-660-1x.png) |
| 3480 | [4× MSAA](2x/P123-3480-4x.png) · [1×](2x/P123-3480-1x.png) | [4× MSAA](4x/P123-3480-4x.png) · [1×](4x/P123-3480-1x.png) |

36 paired comparisons matched packed rows, conics, labels, raw and
filtered densities, phase and field coordinates. The protected 3×3 wake
had zero hits in 1,954 quarters per field. Both [2× gates](2x/gates.log)
and [4× gates](4x/gates.log) passed 13/13, each with 336 zero
`cross_gt_none` records. Linux Vulkan only. Per-material stages and
individual gap records: [2×](2x/stage.csv) · [2× gaps](2x/gaps.csv.gz)
· [4×](4x/stage.csv) · [4× gaps](4x/gaps.csv.gz).

## Method and timing boundary

[Monotone bicubic reconstruction](refine.slang) evaluates a virtual
1/6 m or 1/12 m lattice on demand. Four fine nodes share 16 sparse
source taps; each axis uses slope-limited Hermite interpolation with
endpoint bounds. Bilinear sampling of those fine nodes preserves the
original sampling convention. Pure bilinear refinement at aligned
subdivisions would reproduce the original bilinear function. This
changes interpolation, not the information in the solver grid. The
same four-owner gate, distinct rows, 0.125–0.5 confidence ramp, 0.3125
crossing, θ, particle metrics, markers, depth, shading and Hable apply.

[Nsight Systems query and results](sweep-nsys.json): RTX 2080, 1920×720,
one sequential uninstrumented release run per field at tick 180 with
identical basin dumps. No extra allocation or upsample dispatch; sampling
is inside composite. The observed composite changes are +67.60 µs (7.1%)
and +87.87 µs (9.2%), not isolated shader timings. Composite p95 was
1049.70/1117.08/1131.82 µs (308/316/298 observations). Publication had
52/46/54 observations. Label ranges nest; do not sum them. All three
Nsight Compute handoffs lacked `CUPTI_ACTIVITY_KIND_KERNEL`. Hardware
counters require Nsight Compute for CUDA or graphics profiling for Vulkan.

## Replay

Start with the staged capture and release B binaries and exact 1× field
captures from [the previous experiment](README.md#replay). Use a fresh
scratch directory on a drive with room for captures and two test runtimes.

```bash
e=docs/superpowers/evidence/2026-12-12-live-repro/checkpoint2/rendering
r="$HOME/.cache/ppr-volume-sweep"
for action in stage capture; do
  python3 "$e/volume/sweep.py" "$r" "$s/field-B" "$s/profile-B" "$action"
done
python3 "$e/volume_profile.py" "$NSYS" "$r/p1" "$r/p2" "$r/p4"
for n in 2 4; do
  python3 -B "$e/candidate_gates.py" "$r/tests$n" "$r/p$n" --volume
done
python3 -B "$e/volume/openings.py" "$r" "$s/field-replay/B180" \
  "$s/field-replay/B660" "$s/field-replay/B3480"
```

The [combined patch](../../final.diff) retains the original five
simulation entries plus 19 experiment sources and applies to `fb816633`.
