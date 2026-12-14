# Checkpoint 2 — viscosity, impact energy and P1

**Verdict: retain the current candidate, still blocked for visual acceptance.**
The performance of the water limiter is not explained by removal of local
noise alone. Neither a viscosity-specific setting nor changing the conic
eliminated the visible magma threads. No production parameter change was
adopted. The [updated diff](final.diff) includes the observed limitation.

The reference pair below is `verified-before` (fork at `fb816633`, no cap)
and `verified-after` (retained 0.00225/0.50). The 50 files in each directory
were checked against `before.sha256` / `after.sha256`. The production shader
and both staged copies had SHA-256 prefix `0ce35a71b262a78e` at round start.

## Reproduction on Linux / Clang Dev / Vulkan

Run from the root with the initial Checkpoint 2 candidate built. Each sweep
argument names `waterCap_waterOnset_magmaCap[_magmaOnset]`; magma onset
defaults to 0.00225. A viscosity above 1 selects the second pair. Different
pools are disjoint, so the two choices can be screened in one run. No model
coefficients, solver schedule, area gate or oracle tolerances change.
Each run records all five pools after exactly 0, 90, 178–182, 360, 660 and
3480 published ticks. A rejected candidate exits 255 **after** recording the
last snapshot. `screen.csv` separates the water and magma checks from the
joint leaf result. No trial shaders replace the staged test shaders.

```sh
e=docs/superpowers/evidence/2026-12-12-live-repro/checkpoint2
d=/tmp/opencode/cp2-sweep
b=/tmp/opencode/verified-before
a=/tmp/opencode/verified-after
p=/tmp/opencode/cp2-p1
python3 "$e/sweep.py" "$d" 0.25_0.00225_0.16666667 0.75_0.00225_0.125 0.4_0.00225_0.33333333 0.5_0.0025_0.4 0.45_0.0024_0.2
python3 "$e/sweep.py" "$d" 0.3_0.00225_0.5_0.003 0.35_0.00225_0.5_0.0045 0.375_0.00225_0.5_0.0015
python3 "$e/sweep.py" "$d" 0.5_0.00275_0.25_0.0045 0.45_0.00275_0.25_0.003
python3 "$e/sweep.py" "$d" 0.275_0.00225_0.5 0.325_0.00225_0.5 0.2_0.00225_0.5
python3 "$e/sweep.py" "$d" 0.5_0.00225_0.5_0.001125 0.5_0.00225_0.5_0.0016875
python3 "$e/sweep.py" "$d" 0.5_0.00225_0.5_0.0015 0.5_0.00225_0.5
python3 "$e/sweep.py" "$d" fixed-0.25_0.00225_0.25 fixed-0.3_0.00225_0.3 fixed-0.4_0.00225_0.4 fixed-0.75_0.00225_0.75 fixed-0.5_0.0025_0.5 0.5_0.00225_0.16666667 0.5_0.00225_0.125 0.5_0.00225_0.33333333 0.5_0.00225_0.4
python3 "$e/sweep.py" "$d" 0.5_0.00225_0.5_0.0025 0.5_0.00225_0.5_0.00275 0.5_0.00225_0.75
python3 "$e/tabulate.py" "$b" "$a" "$d"/*
python3 "$e/strands.py" "$b" "$a" "$d/0.5_0.00225_0.5_0.0025" "$d/0.5_0.00225_0.75"
python3 "$e/replay.py" after /tmp/opencode/cp2-repeat
ctest --preset clang-dev-particles -V -O /tmp/opencode/cp2-coverage.log
python3 "$e/p1.py" "$p" "$a" "$b"
python3 "$e/p1_metrics.py" "$p"/verified-* > "$e/p1.csv"
python3 "$e/conic.py" "$p" verified-before verified-after > "$e/conic.csv"
ctest --test-dir out/build/clang-dev -R '^game[.]tests[.]matter_pressure_gpu$' -V -O /tmp/opencode/cp2-pressure.log
ctest --test-dir out/build/clang-dev -R '^(game.tests.element_calibration_gpu|engine.tests.app.(particle_pachinko_gpu|matter_(fork_gpu|material_gpu|adapter|contact_gpu|schedule_gpu|constitutive_gpu)))$' -V -O /tmp/opencode/cp2-verified.log
```

Of 29 staged runs, the identity control, constant cap 0.75, and high-viscosity
cap 0.75 passed the existing impact leaf; 26 exited 255. See [screen](screen.csv)
and [trial logs](trials.log). The leaf is less restrictive than the new water
target. `fixed-` substitutes constants directly. Selecting the **strength**
dynamically changed floating-point results slightly even when the water
strength was still 0.5 (RMS 3.50446 → 3.50471); do not assume unchanged
water from source constants alone. The magma-only onset tests with fixed
strength matched all ten retained water snapshots byte-for-byte. The
unmodified candidate replay exited 0 in 92.01 s and matched all 50 full
snapshot hashes. Flight controls were identical across all 29 trials.

`sweep.csv` uses the same four phases, anisotropy, thin-neighbour definition
and row hashing as `metrics.csv`. `energy.csv` uses integer-phase holes,
detached probes and gaps for direct comparison with `before.log` and
`after.log`. Its bulk columns are mass-weighted squared local mean speeds
in m²/s², averaged over four grid offsets, using bins one to eight cells
wide. All water particles have equal mass. The residual is total mean
squared speed minus the two-cell bulk term. This is a scale decomposition,
not a way to label every flow physical or numerical.

## Impact energy

Water entries are **four-phase void cells² / detached probes / four-phase
gap cells² / RMS m/s**. `fixed-` trials here have the same gain for both
liquids. All use onset 0.00225 except where noted.

| Cap | 180 | 360 | 660 |
|---|---|---|---|
| Off | 35.63 / 456 / 679.25 / 7.00 | 118.44 / 223 / 410.88 / 3.36 | 150 / 20 / 31.63 / 0.66 |
| 0.25 | 17.63 / 61 / 149.38 / 3.63 | 60.63 / 105 / 22.50 / 1.43 | 64.19 / 48 / 9.63 / 0.42 |
| 0.30 | 22.13 / 43 / 121.81 / 3.73 | 58.88 / 67 / 42.75 / 1.53 | 79.19 / 34 / 9.31 / 0.49 |
| **0.50 retained** | **18.25 / 29 / 120.25 / 3.50** | 59.31 / 57 / 14.75 / 1.81 | 70.44 / 39 / 13.06 / 0.52 |
| 0.50 onset 0.0025 | 21.38 / 0 / 126.75 / 3.66 | 62.13 / 61 / 33.44 / 1.73 | 79.63 / 25 / 7.06 / 0.49 |
| 0.75 | 25.13 / 23 / 145.19 / 3.34 | 76.25 / 70 / 29.44 / 2.01 | 82.63 / 32 / 8.38 / 0.62 |

Only the retained **water** setting met both ≤20 and ≤50 in this sweep.
The same conclusion holds for integer-origin void alone. This is not a
mathematical 3.5 m/s bound: weaker or later attenuation recovers speed,
but none of those samples retained both required impact metrics.

At 180 the retained limiter reduces mean squared speed from 49.01 to 12.28.
The two-cell bulk contribution drops 48.53 → 12.16 while the residual drops
0.480 → 0.125. About 99% of the difference lies in coherent motion at that
scale; even eight-cell bins account for 89% of it. The central 95% horizontal
span shrinks 90.80 → 67.83 cells. Horizontal RMS drops 5.33 → 2.10 m/s,
vertical 4.54 → 2.80. By 360 the span recovers to 89.22 vs 87.87 cells.
The unimpeded controls match, but the limiter changes bulk impact dynamics;
it cannot be described as just filtering numerical shear. A coherent jet
may itself be a numerical artifact. There is no physical ground truth here.

## Magma

Entries: **thin count / mean anisotropy / four-phase enclosed cells²**.
All trial rows shown here keep the water parameters at their retained values.

| Setting | 180 | 660 | 3480 |
|---|---|---|---|
| Off | 38 / .531 / 23.88 | 27 / .524 / 53.38 | 34 / .484 / 82.75 |
| Retained | 38 / .511 / 21.00 | 27 / .523 / 58.88 | 51 / .475 / 73.63 |
| Cap 1/6 | 40 / .530 / 23.50 | 32 / .527 / 60.19 | 58 / .488 / 80.81 |
| Onset .0025 | 38 / .516 / 22.88 | 27 / .525 / 53.88 | 36 / .472 / 72.63 |
| Cap .75 | 34 / .504 / 18.81 | 33 / .520 / 62.06 | 49 / .484 / 68.31 |

Onset .0025 reduced thin counts but failed the existing integer-origin
void gate: 22.25, required <21.5. Cap .75 passed but at 660 detached probes
rose 115 → 152 and largest hole 4.75 → 23.25. At 3480 it reduced thin
count by just two and increased anisotropy. [Frozen samples](strands.png)
show ordered strands in all four columns (off, retained, onset .0025,
cap .75). No clamp of the sign-reversing viscosity term was used.

## Coverage

The standard preset passed both tests (274.11 s generation, 134.26 s
coverage, total 408.37 s). All 336 ROI lines have `cross_gt_none=0`.
`standard-coverage.log` retains the table. That fixture uses the ordinary
basins and MSAA sample 0, not the pachinko bed or the four-footprint average.

`p1.py` builds a **separate** test executable using the configured Ninja
compile/link commands and a scratch copy of the test fixture. It binds a
single-sample RGBA16F color attachment and matching D32 visibility with no
resolve. `GridPass::renderParticleSurfaceLayer` selects the unchanged
`fragmentParticleSurfaceLayerSingle`. The 1280×720 P1 window has a guarded
640×360 inner raster covering 96×54 cells. Each output is the real four-tap
average, not an average of threshold decisions. Readback is before cubic
upscale and scene composition. Positions are translated by (-155,-34) for
water and (-275,-34) for magma to put the shell floor at fixture y=3.
Radius, displacement and enabled status come from the frozen rows. As in
the standard harness, the palette is synthetic and visibility is clear:
no terrain or moving-body occlusion, no live orientation history. These
are coverage records, not final shaded gameplay frames.

All six invocations passed, producing 36 readbacks and 108 ROI lines.
`p1.csv` counts strict mean D > theta. `gt_zero` requires an exactly zero
average of nonnegative source words, so all four source words were zero.
No averaging of bit masks is interpreted as a categorical source. The
independent `gt_zero_conic` check also found zero above-threshold pixels
without a reconstructed conic. This does not exclude individual footprint
misses, sub-threshold gaps or a masked failure behind a contributing sample.

| Retained magma tick | Isotropic vs native threshold flips | Full target vs native flips | Native above threshold | Native D>theta, source zero |
|---:|---:|---:|---:|---:|
| 180 | 73 | 72 | 35,580 | 0 |
| 660 | 95 | 11 | 35,842 | 0 |
| 3480 | 6 | 0 | 36,393 | 0 |

`native` uses a fresh publication and the unmodified slew of 32. Scratch
`isotropic` and `settled` set the amplitude slew to 0 and 255 respectively,
with identical rows and the same target angle. Settled means the full
**computed** bias/stretch, not the maximum possible stretch. At 3480 the
settled and native records are identical. The [density crops](verified-after-conic.png)
show ordered strands even when isotropic. The conic is not the primary
source of this pattern. The [tick-180 mask](p1-t180.png) also shows why
probe area alone is insufficient: the retained water sheet closes around
a large wake. Enclosed below-threshold pixels rise 283 → 4601 although
the separate source-zero enclosure count falls 6729 → 4437. Black is
exterior, burgundy enclosed below-threshold, blue/orange above-threshold.

## Final validation

[Eight required gates](gates.log) passed in 164.51 s, including the 8.12 s
focused test and the pool/no-hole leaf. [Full pressure](pressure.log) passed
in 916.78 s through tick 3700 with 21,731 rows. Linux Vulkan only;
Windows/D3D12 remains unrun. `final.diff` applies to `fb816633` in a clean
temporary index. Existing suite, reproducer and other developer edits remain
outside the scoped patch.
