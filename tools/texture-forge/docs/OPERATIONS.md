# Operations

## 1. Environment

| Need | What is present in this workspace |
|---|---|
| Python (procedural + validation) | system `python3` with NumPy, OpenCV 5.x, Pillow |
| Python (diffusion) | `.venv/bin/python` with `torch 2.15.0+cu132`, `diffusers 0.42.1`, `transformers`, `accelerate` |
| GPU | RTX 2080, 8 GB VRAM (SDXL-Turbo runs with sequential CPU offload + attention slicing) |
| Weights | local under `.models/` (no cloud calls at generation time) |
| Test runner | no `pytest` installed; use `python3 tests/run_tests.py` |

Use `.venv/bin/python` for anything that imports `torch`/`diffusers`. The
procedural and validation paths intentionally work on the system interpreter.

## 2. Commands

### Procedural pipeline

```bash
python3 ppr_generate.py                  # all assets + both sheets, ~25 s
python3 ppr_generate.py --quick          # 256² materials / 128 px tiles
python3 ppr_generate.py --iterate        # grid-search per-pebble params first
python3 validate_ppr_assets.py --out output
```

`--iterate` prints the chosen params and embeds them in `manifest.json.tuned`.

### Diffusion pipeline

```bash
# plumbing only, no GPU, reuses output/ albedos
python3 ppr_generate_diff.py --dry --quick
python3 validate_ppr_assets.py --out output_diff

# real run (recommended quality)
HF_HOME=$PWD/.models/hf \
PYTORCH_CUDA_ALLOC_CONF=expandable_segments:True \
  .venv/bin/python ppr_generate_diff.py
python3 validate_ppr_assets.py --out output_diff
```

Useful flags (from `ppr_generate_diff.py --help`): `--out`, `--size`, `--tile`,
`--seed`, `--quick`, `--steps`, `--guidance`, `--img2img-strength`,
`--model {sdxl-turbo,sd15}`, `--cpu-workers`, `--dry`.

Defaults: SDXL-Turbo → 3 steps, guidance 0.7, strength 0.55; SD 1.5 → 20
steps, guidance 7.5, strength 0.55. Reference run: **74.85 s** total,
stage-A per material 8.4–11.3 s.

### Reference measurements

```bash
python3 analyze_reference.py            # rewrites reference_spec.json + ref_crops/
```

Run this only when the reference sheets or crop definitions change; it is the
input to every G2–G4 comparison. It re-measures all three sheets and writes 21
named material/crop entries plus palette panels into `reference_spec.json`.

### Tests

```bash
python3 tests/run_tests.py              # standalone runner (no pytest needed)
# or, if pytest is installed:
python3 -m pytest tests -q
```

### Export to the game pack (optional)

```bash
.venv/bin/python ppr_export_stylized.py             # anchors (GPU) + export
.venv/bin/python ppr_export_stylized.py --no-gpu    # reuse cached anchors
```

This writes `/home/bek/Projects/ppr/assets/worldgen/stylized` by default. It
assumes the target game project exists; read the module docstring before
running it in a different checkout.

## 3. Output inventory

### Procedural — `output/` and repo root

```
output/
  materials/<7 materials>/   albedo normal emissive height ao roughness
                             material_id wetness fog transmittance  (.png)
  variants/<7 materials>/    variant_0..3.png
  tiles/                     case_00..case_15, bridge, blob (+ *_mask.png),
                             atlas_preview.png, autotile_demo_map.png
  bombing/                   naive_tiling.png, texture_bombing.png,
                             variant_0..3.png
  modules/                   7 environment PNGs
  qa_contact_sheet.png
manifest.json                root, procedural manifest
PPR_env_generated.png        sheet 1 (1448×1086)
PPR_env2_generated.png       sheet 2 (1024×768)
validation_report.json       last validation run (see caveat in VALIDATION.md)
VALIDATION.md                human-readable last report
```

### Diffusion — `output_diff/`

```
output_diff/
  cache/<material>_master.png        stage-A master albedo
  materials/<7 materials>/           same 10 channel filenames
  variants/<7 materials>/            variant_0..3.png
  tiles/                             18 tiles + masks + preview + demo map
  bombing/                           naive vs bombed + variants
  modules/                           7 modules
  sheets/PPR_env_generated.png       diffusion sheets
  sheets/PPR_env2_generated.png
  qa_contact_sheet.png
  manifest_diff.json                 manifest + "diffusion" block
```

### Manifests

`manifest.json` and `manifest_diff.json` share:
`generated_by`, `seed`, `size`, `tile_size`, `materials`, `channels`,
`variants_per_material`, `transitions`, `modules`, `runtime_sec`, `sheets`,
`autotile_demo`. The diffusion manifest adds `diffusion` (mode, model, steps,
guidance, img2img strength, stage-A seconds, per-material channel stats).

## 4. Determinism

- All procedural randomness flows from `np.random.default_rng(seed)` with
  `--seed` (default 7). `--iterate` selects params deterministically.
- The diffusion stage uses `stable_seed()` and deterministic CPU finishing;
  the same seed + cache state reproduces the same channels.
- Delete `output_diff/cache/` after prompt/strength changes; otherwise stage A
  may be skipped in `--dry` or reuse stale masters.
- The sheets read the *previous* `validation_report.json` for the gate line.
  Run generate then validate; the sheet line updates on the next generation.

## 5. Resource notes

- Procedural generation is CPU-bound and single-digit seconds per material at
  512².
- SDXL-Turbo on 8 GB requires `variant="fp16"`, `torch_dtype=float16`,
  `enable_sequential_cpu_offload()` and `enable_attention_slicing()`; the
  sampler circularises the UNet *before* offload. Do not call `.to("cuda")` on
  the pipeline afterwards.
- `enable_vae_tiling` does not exist on SDXL pipelines in diffusers 0.42;
  don't re-add it.
- Stage B is a `ProcessPoolExecutor`; its jobs must stay torch-free and
  picklable (`functools.partial` of a module-level function).

## 6. Housekeeping

- Keep generated trees (`output/`, `output_diff/`, `.models/`, `.venv/`) out of
  version control; they are reproducible from code + seeds.
- The repo is not a git repository in this workspace. If you initialise one,
  commit code, `reference_spec.json`, `ref_crops/`, and docs; ignore the
  generated trees.
- `generate_sediment.py` and the `sediment_*_production.png` files are earlier
  exploration artifacts; leave them untouched unless you deliberately retire
  them.
