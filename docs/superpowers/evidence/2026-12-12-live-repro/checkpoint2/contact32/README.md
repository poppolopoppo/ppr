# 32×4 emitters — final-stage split and pitch-scale contact

**Reject B.** The user authorized the final-stage split after the
single-dispatch review. The isolated Linux/Vulkan game rejected B on
signal 85 (magma rows 6919 and 6922, field 17). O remains the working
tree. Neither the split nor the contact law is a production patch.

## Missing synchronization point

`lib/engine/matter/Matter.Gpu.cpp:776–853,1961–1986` binds one working
hot buffer and issues one indirect dispatch per fused stage. The global
barrier follows that dispatch. `assets/shaders/pbmpm/solver.slang:616–707`
gathers into local `p` and `d`, calls `integration` on the last stage,
saves the updated row, then uses the constrained copy for scatter at the
old position. `fork_core.slang:78–97` loads and stores the same `g_hot`.
There is no published array of final translations at old centres.

An endpoint reading its partner can see either the previous iteration
or an already integrated neighbour, never a guaranteed snapshot between
gather and drift. An atomic sum alone cannot ensure every incident pair
has contributed before a row moves. `GroupMemoryBarrierWithGroupSync`
only covers one workgroup. Spinning for all groups risks deadlock when
resident groups prevent unscheduled ones from running. Re-gathering both
ends does not solve in-place position mutation or the completion of
two-ended reductions.

`sparse_grid.slang:32–36,136–166` bins by six cells, splits even a
single bucket into 64-row groups and uses atomic insertion order. A
bucket is not one synchronization domain. The flat 3480 water sample
has 3,411 distinct pairs at d≤.5, 202 crossing bucket boundaries,
107 of those approaching, and 133 water rows in the fullest bucket.
These are distance candidates before terrain rejection, not impulses.
The initial flat seed alone has 448 tangent pairs across buckets.

**Implemented in the experimental overlay:** split only K5's
last dispatch. (1) Publish old centres and final gathered state without
integrating; clear per-row accumulators. Barrier. (2) Bind the existing
bucket index and active ranges, traverse all chunks and adjacent buckets,
evaluate each canonical ID pair once from immutable inputs, test terrain,
and accumulate checked, quantized opposite impulses and degrees. Barrier.
(3) Consume the completed sums, apply to transport and carry, integrate
with O's terrain handling, retain old-position scatter and error handling.
No CPU wait or new grid solve. (4) Check relative swept segments using
the **published candidate endpoints after terrain**, before host acceptance.
The third added dispatch is necessary because another workgroup may not
have integrated its endpoint when (3) runs. This tests straight endpoint
chords, not all intermediate legs of a sliding terrain trajectory. Fail
on reversed centre ordering inside the radius, or an outside-to-outside
chord entering the contact disk. The second condition can reject a graze.

`PPR_TRIAL` unset selects fused, `S` forces the split with pair work
disabled, `B` enables contact. The active variant uses immutable row
indices in a fixed inventory as canonical IDs (`i<j`); the two ends
must have equal property index, mass and quarter area. The same signed
integer kick in displacement units is added and subtracted at scale
2²⁶. The degree reservation rejects >12; a magnitude check before
conversion bounds every partial sum by 12×2²⁶ regardless of insertion
order. No fixed neighbour list. Check bucket generation/ranges, use a
pair hash at coincidence, reject terrain-crossing links with the existing
contour sweep. Field 18 rejects >.05 cell relative gathered displacement
at contact. Field 13 bounds individual endpoint travel at .5, so the
one-cell search includes centre crossings. No impulse on the terrain law.

**32×4 live map:** seven sparse discovery dispatches and five pairs of
grid initialization and solve give O 17/substep, 136/tick. S and B
use 20/substep, 160/tick. Three extra device dependencies per substep
plus one tick counter clear/barrier. Scratch: 10 32-bit words per row
(old centre, prior and gathered translations, Q, two impulse components,
degree) plus 128 counter bytes = 491,648 device bytes at 12,288 rows;
128 more readback bytes. The host also retains 24 extra root objects per
tick and an extra pipeline; their driver allocations are not measured.
Kernel hardware-counter attribution requires Nsight Compute.

## Parameters as authorized

The latest request specifies **ratios**, superseding the raw constants
in the [prior proposal](../lattice/README.md). Do not divide them by
mass a second time. `R_i=√V_i/2`, `r_c=R_i+R_j=.50` for V=.25.
For d≤r_c use `max(0,k(r_c−d)−cu)` along the normal; zero outside.
No tangential force, wall restitution or pressure change.

| Liquid | m | k/m | c/m | k | c | stability LHS | upper k/m |
|---|---:|---:|---:|---:|---:|---:|---:|
| Water | .25 | 28000 | 2 | 7000 | .5 | 3.1167 | 36480 |
| Magma | .70 | 19600 | 5.6 | 13720 | 3.92 | 2.6017 | 33024 |

At h=1/480 and z=12 the frozen normal network bound is
`2z(h² k/m + 2h c/m)<4` (kick then drift; graph stiffness bounded by
twice maximum degree). The ratios fit without adjustment; this does not
establish nonlinear coupled stability. 16-row static chain compression
at 29.4 cells/s² would be .0168 and .024 cell. No inward cutoff change.

## Reversals — 32×4 live B, completed ticks only

[Substep counts summed by tick](reversals.csv). Compare normal motion
just before versus after the **last** gather at frozen positions, then
after summed kicks. A reversal is negative to nonnegative, no speed floor.
Outside means (.50,1], inside means ≤.50 cell. Count unordered pair
observations, not persistent unique encounters. The last gather includes
shared grid velocity, constitutive response and nodal projection; this
does not isolate pure sharing, detect stops in earlier iterations, or
prove a permanent lock.

| 32×4 B, ticks | outside approaching → stopped | inside approaching → grid stopped | inside after gather → kick stopped |
|---|---:|---:|---:|
| Water 1–84 | 3650658 → 133930 | 1270866 → 65084 | 1274053 → 179126 |
| Magma 1–84 | 3430860 → 296347 | 1150252 → 106721 | 1148769 → 110472 |
| Water 45–84 | 1914748 → 11375 | 620780 → 3906 | 623993 → 101416 |
| Magma 45–84 | 1937845 → 9454 | 648261 → 3681 | 648323 → 80056 |

Outside stops exceed inside **grid** stops in raw counts; the outside
band also contains more approaching pairs. Including contact, early stops
dominate the full prefix for magma but not water. In 45–84 the kicks
dominate both. Only 28,354 water and 20,663 magma outside stops have
either endpoint Q>1 in the full prefix. Near-zero sign changes in free
fall count too. Do not extrapolate to the missing 178–182 impact window.

## First gate and flat A results

[First gate log](pachinko.log): clang-rel `particle_pachinko_gpu`
passed in 3.00 s, no bound edits. All published tick-180 values match
the supplied baseline: water occupied 2942, detached 456, void 33,
largest 3.75, bridge 694; magma 2878, 1439, 21.5, 1, 112.75. Water
detached 381–803 and bridge 681–732.75 at 178–182. Four-phase and
peak checks passed but individual values are not printed. This test
does **not** instantiate the lab generator. Its local mask at
`App.MatterGpu.Tests.cpp:5208–5221` has a 4×2 rectangle and two
splitter levels. A pass cannot establish equivalence on the live map.

[Live flat](flat.csv) and [RDF](flat-rdf.csv): both liquid GPU row
hashes match the old lamp-free flat probe at 0 and 3480. At 3480:

| Liquid | RMS m/s | first peak | g(.50) | ψ4 / ψ6 | ordered | nearest <.45 / band / >.55 | pairs <.45 |
|---|---:|---:|---:|---|---:|---|---:|
| Water | .02287 | none | .843 | .560 / .429 | .81% | 85.91 / 13.05 / 1.04% | 2594 |
| Magma | .02040 | .275 | .928 | .884 / .648 | 2.12% | 93.42 / 6.58 / 0% | 2872 |

## Re-measured pachinko A

All 21 full particle snapshots match historical O exactly. Across
126 mode captures, packed rows, conics, orientation histories and cameras
also match. Raw samples and HDR hashes differ. The authored emitter
change is real; no motion change was detected at these checkpoints.

| 16×2 historical O = 32×4 current O | peak | g(.50) | ψ4 / ψ6 | ordered | nearest <.45 / band / >.55 | pairs <.45 |
|---|---:|---:|---|---:|---|---:|
| Water 180 | none | .746 | .502 / .408 | .13% | 89.65 / 7.45 / 2.90% | 3111 |
| Magma 180 | .400 | .682 | .839 / .531 | 5.99% | 79.30 / 20.64 / .07% | 2506 |
| Water 3480 | none | .678 | .480 / .389 | .07% | 83.63 / 9.24 / 7.13% | 2736 |
| Magma 3480 | none | .816 | .570 / .444 | .20% | 89.29 / 9.34 / 1.37% | 3285 |

[Lattice](pachinko.csv) · [RDF](pachinko-rdf.csv) · [character](character.csv).
Both O revisions pass: incoming RMS 4.6236, outward 3.4089 m/s,
linger 16, cleared 92, slow 9, up 27.51%, impact RMS 9.2565 m/s,
span 90.642 cells, strings 0. The live 32×4 water tick-180 readings
are 2894 occupied, 442 detached, void 133.25 (four-phase 132), largest
88 cells². Do not mix with the two-tier CTest numbers above.

[Air](air.csv) · [audit](audit/controls.csv). The 32×4 O wake has
zero hits on 13,419 render probes and ≥5.456 cells centre clearance
from the square. The historical terrain-intersecting square has 133
hits. Five P1 long-thin water openings and zero magma, identical to
historical O. The old C bubble coordinates are empty but not enclosed
on O at 1/50-cell sampling. They cannot stand in for O's own pockets.
The audit records 2,356 O bubble probes and 1,550 stream probes; these
are baseline masks, not evidence of B preservation.

## Split isolation, contact results and verdict

[Parity](parity.csv): S runs the split with no forces. Every byte of
all 21 live and two flat snapshots matched O (45,220,760 bytes compared,
including both inventories). The tick-80 profiling captures also match.
The [unchanged harness on S](split-character.csv) passed with exactly
O's scores. This is distinct from the no-switch fused path. S therefore
did not cause the measured loss of outward motion.

| 32×4 live map | O | S | B | Required |
|---|---:|---:|---:|---:|
| Incoming RMS m/s, 30 | 4.6236 | 4.6236 | 4.6233 | 4.5–4.75 |
| Outward m/s, 60 | 3.4089 | 3.4089 | **1.3588** | 2.7–4.1 |
| Linger / cleared, 89–91 | 16 / 92 | 16 / 92 | unavailable | ≤24 / ≥80 |
| Slow / rising, 178–182 | 9 / 27.51% | 9 / 27.51% | unavailable | ≤20 / 20–35% |
| RMS / span / strings, 178–182 | 9.2565 / 90.64 / 0 | same | unavailable | 7.4–11.1 / 80–96 / ≤1 |

[B prefix](prefix.csv): tick-60 outward speed fell 60.1% despite
64.65% ordered water and 92.90% nearest distances in band. The
unchanged character CLI read through 60, then failed closed on missing
89. The game rejected tick 85 before publication. Therefore there is
no B result at pachinko 178–182, 300 or 3480. No substituted replay or
continuation past the guard.

| 32×4 flat 3480 | first peak | g(.50) | ψ4 / ψ6 | ordered | nearest <.45 / band / >.55 | pairs <.45 |
|---|---:|---:|---|---:|---|---:|
| O water | none | .843 | .560 / .429 | .81% | 85.91 / 13.05 / 1.04% | 2594 |
| B water | .500 | 8.691 | .449 / .514 | **8.37%** | 0 / 99.67 / .33% | 0 |
| O magma | .275 | .928 | .884 / .648 | 2.12% | 93.42 / 6.58 / 0% | 2872 |
| B magma | .500 | 8.969 | .419 / .529 | 5.11% | .20 / 99.71 / .10% | 3 |

[All and interior](pool-comparison.csv) · [curves](pool-comparison-rdf.csv).
B water RMS .0210 m/s; interior ordered only 6.32% despite 99.92%
in band. The mechanism establishes radial spacing but misses the 25%
ordered threshold even away from walls. Angular order and coordination
are independent requirements. The three remaining short magma pairs
are outside the fixed bulk region.

**Sweep and determinism.** Independent 84-tick runs produced the same
full snapshot SHA256 `f823bcd4ba8cc90a2bb8e3446c5366dd2c6334909b998f90665482ac2d03cae7`.
Independent 85-tick runs and the longer attempt reproduced the same
completed counters, followed by flag 512, field 17, pair 6919/6922.
The diagnostic-only replays recorded a positive endpoint dot product,
start .5000007153, closest float .4999999702, end .5000001192.
The relative endpoint vectors were `(-14481/32768,-479/2048)` and
`(-7231/16384,-30799/131072)`. Minimizing squared separation along
the chord with exact rationals gives t=.702230696 and
`d_min²−.25 = −190591/28158879334400` (d_min=.49999999323).
This was a very shallow grazing intersection, **not** a swap of
centres. The outside-to-outside guard remained active. Even ignoring
that event the character and ordering failures each reject B.

The inventory hashes cover ID, physical volume, mass, material/phase
and solver mass/area. No changes detected over the captured prefix or
between flat A and B. [Matched air](matched-air.csv) covers 0/30/45/60
and flat 3480, all modes: 0/3195 wake hits per variant, minimum physical
clearance 5.4565 O and 4.0088 B. O had two long-thin openings in the
flat mode-3 view, B zero. No B impact or later live evidence for
protected cavities, separated streams, bubbles, bridges or larger
openings. Those gates are unverified, not passes.

## Cost — 32×4 pachinko, Linux Vulkan, 1920×720 P1, ticks 1–80

Three sequential Nsight Systems captures, same release instrumentation,
one per variant. [Submit query](submit.json) matches the enclosing
`vkQueueSubmit` to the start of `PBMPM.Tick` within 2 µs, 80 distinct
ticks and 80 matches each. This includes GPU dependencies and diagnostic
copies, not a CPU frame measurement. The begin-label timer for Tick is
not the whole submit. Single-run deltas, not confidence intervals.

| 32×4, µs median (n) | fused O | split S | contact B |
|---|---:|---:|---:|
| GPU submit | 4285.740 (80) | 4488.444 (80) | 13214.272 (80) |
| GPU submit p95 | 5380.956 | 5802.543 | 17133.795 |
| PBMPM.Fused4 | 87.969 (104) | 122.097 (114) | 789.683 (114) |
| Trial.Pairs | — | 4.481 (640) | 557.010 (640) |
| Trial.Consume | — | 72.833 (149) | 71.457 (101) |
| Trial.Sweep | — | 4.481 (112) | 567.282 (100) |

S−O +202.704 µs/tick (+4.73%). B−S +8725.828 µs/tick for active
pair work, swept validation and the resulting trajectory. B/O 3.08×.
[Label query](nsys.json): ranges nest and not all labels are present;
do not sum medians. [Adjacent label gaps](gaps.json) were 31 ns median
for both transitions on both variants. This is marker spacing, **not**
the cost of synchronization. [Workload inventory](workload.json) has
submit and debug labels only, no standalone barrier interval, so the
stall component is not separately identifiable. No CUPTI kernel table.

## Gates — isolated clang-rel test fixtures, not live-map captures

[Logs](gates.log), exact CTest command arguments with staged binaries,
unmodified assertions. Six of eight passed. Fork, contact, material
(including pool), constitutive, adapter and element calibration passed.
Water/magma compression separation .000138718 exceeds .0001. Pachinko
failed at `App.MatterGpu.Tests.cpp:5240`, flag 512 field 17 rows
3646/3836, before the bounds verdict. Schedule failed at line 8281:
`7+2*iterations` excludes the three new dispatches; reproduced with S,
so this is a split failure, not a force-law failure. No test edits.

Full Frontier pressure passed 3700 ticks, including the late dig. Of
73 logged samples the largest absolute displacement and affine entries
were .05080732 and .02762126 (<.1). The 3700 status counters recorded
zero eligible contacts: this exercises the split, not loaded pair
stability. No Windows/D3D12 run. Do not promote either change.

## Capture protocol

`game/colony/WorldGen.LightingLab.cpp` SHA256
`a8e9b66f101a82da650d6b8a3b3f115085e1610902f61e8e03f471ef722d7b60`;
`WorldGen.cpp` passes true to the lab builder. Production 52/40/28/16
splitters, +62 spawn, 32×4 emitter at +84. Flat uses an isolated game
object with stairs omitted and spawn +2, retaining the same emitter
and production world path (generated source SHA256
`bd9f569a6ac13ff850e9fd3f8902abe34d0a5a53f04253cc2b91d5f0a10921da`).
Historical flat was a headless fixture **without** a lamp, not a 16×2
emitter experiment. The old live pachinko fixture had 16×2 emitters.
All comparison inputs use the same O solver/fork as `fb816633`.

Run from `/home/bek/Projects/ppr` with current clang-rel objects and
fresh output paths. Run game captures serially. One initial tick-90
capture failed GPU allocation during concurrent flat capture; its
incomplete directory was isolated and excluded.

```bash
e=docs/superpowers/evidence/2026-12-12-live-repro/checkpoint2
r="$HOME/.cache/ppr-contact32"
ctest --test-dir out/build/clang-rel -R '^engine[.]tests[.]app[.]particle_pachinko_gpu$' -V --no-tests=error
python3 -B "$e/rendering/stage_surface.py" "$r-stage" --study
python3 -B "$e/study/capture.py" "$r-stage" "$r" O
python3 -B "$e/rendering/stage_surface.py" "$r-flat-stage" --study --flat
TICKS=0,3480 python3 -B "$e/study/capture.py" "$r-flat-stage" "$r-flat" O
export PYTHONPATH="$HOME/.cache/ppr-study/py"
python3 -B "$e/contact32/baseline.py" "$r-flat" "$r"
python3 -B "$e/character/character.py" "$r" --candidate O --csv "$e/contact32/character.csv"
python3 -B "$e/study/audit.py" "$r" O --wide-lamp
```

Trial sources are archived locally in `contact32/` only; `final.diff`
excludes the rejected overlay and its launchers. `stage.py` builds the
isolated module object, compiles the two trial entries and fused wave
entries to SPIR-V, and relinks against the instrumented O objects.
Generated C++ format-fix/check/semantic exits 0/0/0 (32 advisories).
For S, symlink `check/S` and `check-flat/S` under the build to the
two game runtimes and run `capture.py` with `PPR_TRIAL=S`, tag S, same
ticks as O. `run.py BUILD profile early repeat flat gates` drives the
serialized B captures and fixtures. `witness.py BUILD` and `--vectors`
are rejection-only replays. Use `collect.py BUILD parity stops rejection
partial pool coverage gates` after a `probeB` launch targeting 182.
Profiles use `--sample=none --cpuctxsw=none --trace=vulkan,vulkan-annotations
--vulkan-gpu-workload=individual`; run the recorded queries via the
Nsight Systems skill `report-query` on each corresponding report.
