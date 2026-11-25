# Fine CH publication: reproduction

From the checkout root, with Python and NumPy (recorded: CPython 3.14.10, NumPy 2.5.5):

```sh
cd docs/superpowers/evidence/2026-11-26-ch-temporal-model
export OPENBLAS_NUM_THREADS=1
python3 -B angular.py > angular.txt
python3 -B spatial.py > spatial.txt
python3 -B cost.py > cost.txt
```

The `.txt` files are the complete stdout tables. No input assets, GPU, engine binary, or network needed. The only random series uses seed `20261126` (`spatial.py:141–149`). For a non-overwriting check, pipe each script's stdout to `diff - angular.txt` (or the corresponding output).

- `angular.py:25–80,99–144`: continuous RGB lobe, numerical sector integrals, projection, decoded-value codecs, four-parent parallax gather; `angular.py:145–186,190–212`: steady temporal comparison and accepted-quadrant lamp step. `model*` = uncompressed CH reconstruction error including sampling and filtering; `pack*` = packed-history output minus the same float-history output. `bias` and `flicker` are for float history; `packedSD` is for the published history. All norms are RMS over angles, RGB, orientations and measured frames unless noted. `irrRMSE` uses the in-plane diffuse transfer including π. `*-f32` means **unpacked reference**, calculated in double; not a shader instruction/roundoff emulator. The parent radiance is rounded to FP16.
- `spatial.py:15–49,50–80`: scalar irradiance with controlled spatial frequencies, 2×2 native-cell average, fixed two-cell publication centres, displaced gathers, cyclic EMA, subcell reconstruction, and independent temporal/spatial errors. A common spatial envelope multiplying every angular sector factors through a linear CH fit, so spatial blur is measurable even with DC only. `gain` here multiplies the jitter displacement; it is not the EMA pole. Frequency, forced fallback, step and independent-noise controls: `spatial.py:81–151`.
- `cost.py:1–19`: analytic loop trips and logical bytes; no assumed cache hit rate, GPU throughput or measurements in milliseconds.

See the [evaluation](../../plans/2026-11-26-ch-temporal-model-evaluation.md) for source correspondence, variant definitions, limitations and proposed acceptance gates.

## P1 bloom off

`p1_readers.py` and `p1_formats.py` replay from `p1-gap.png` with NumPy and Pillow. `p1_readers.py` can also take the hash-checked original `175919` PNG; it regenerates the lossless crop and the side-by-side reader substitution. The raw stdout is in the matching `.txt` files. `p1_gpu.py` measures the isolated readers in a hidden OpenGL context with PyOpenGL, GLFW and a real GPU; `p1_gpu_repeat.txt` is an independent repeat.

The Vulkan engine run is a baseline, not a candidate trace. `p1_pose_results.json` contains the timing rows (nanoseconds), report hash, executable identity, readiness and final-state evidence. `p1_pose_window.sql` selects complete frames and same-frame ordered terrain labels; `p1_pose_labels.sql` counts nondegenerate background/terrain label intervals separately. Local native report: `out/diagnostics/ch-p1-reader-pose/systems.nsys-rep`. To recollect on Linux x86-64 with this exact game binary, from the checkout root:

```sh
export P1_NSYS="$(command -v nsys)"   # absolute path to real Nsight Systems CLI
E="$PWD/docs/superpowers/evidence/2026-11-26-ch-temporal-model"
python3 scripts/profile_lighting.py capture --tool systems --workload frozen \
  --exe "$PWD/out/build/clang-rel/game/app.game" --nsys "$E/p1_pose_nsys.py" \
  --backtrace fp --output "$PWD/out/diagnostics/ch-p1-reader-replay"
```

`p1_pose.gdb` sets three fixture inputs before readiness (profile startup bloom flag, publication-overview pitch and XY); it changes only process memory and its temporary breakpoints are gone during measurement. Verify `ready.json` reports `(35.087,26.986)` and `post.bloom=false`, and the launcher log reports `.021888889 m/px`. The ordinary frozen profile otherwise **overwrites** startup pose/bloom; its timings are not substitutes. Run the two read-only SQL queries against the native report via the Nsight report-query interface (DuckDB, not SQLite `median`).

## Format C trial

The matched Stage 1 run artifacts are in `out/diagnostics/ch-reader-format/`.
`baseline/` and `stage1/` each have `timing-{05,06,07}/frozen.png` and a
same-stem reproduction sidecar for the final candidate. `ready.json`,
`final-state.json` and `launcher.stdout.log` witness the pose and frozen
settings. `timing-summary-rne.jsonl` contains the bounded report-query rows,
including the per-run percentiles, and `visual-comparison-rne.log` contains
the registered original-site comparison and within-variant controls.
`timing-{02,03,04}/` and the unsuffixed summaries are the earlier cohort
before explicit alpha rounding. `timing-01/` used the profiling defaults
and is excluded. The historical `175919` capture and its app-written
sidecar are kept separately under `baseline/`. The matched sidecars are
generated from the capture witness because `--capture-frame` writes only PNG.

## Stage 2 background reader trial

In `out/diagnostics/ch-reader-format/`, the `stage1/timing-{08,09,10}/` and
`stage2/timing-{08,09,10}/` directories hold the frozen before/after PNGs and
same-stem sidecars. The matched engine-only captures keep Performance closed;
the adjacent ready/final-state records verify frozen tick zero, the requested
pose, sky hour 8, P1, bloom off and manual EV0. Use
`stage2/visual-comparison.log` for paired original-site knee scores and
lit/shaded strip controls, and `stage2/timing-summary.jsonl` for the native
report-query results. The shader probe and toolchain logs are under `stage2/`.
