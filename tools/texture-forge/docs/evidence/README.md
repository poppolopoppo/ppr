# Validation evidence archive

`validate_ppr_assets.py` always rewrites `validation_report.json` and
`VALIDATION.md` at the repository root, so the root pair only describes the
most recently validated tree. These copies preserve a snapshot of each
backend.

| File | Tree | Result | Command |
|---|---|---|---|
| `diffusion_validation_report.json` / `diffusion_VALIDATION.md` | `output_diff/` | **11/11** | `python3 validate_ppr_assets.py --out output_diff` |
| `procedural_validation_report.json` / `procedural_VALIDATION.md` | `output/` | **7/11** | `python3 validate_ppr_assets.py --out output` |

Snapshot taken on 2026-11-11. The diffusion tree was generated with
SDXL-Turbo, 3 steps, guidance 0.7, img2img strength 0.55, 512², seed 7
(see `output_diff/manifest_diff.json`). The procedural tree was generated with
`python3 ppr_generate.py` (512², seed 7, 25 s) from the current working code.

The procedural failures at snapshot time are G1 (`cavern/albedo` seam 31.003),
G2 (`water` 4 ramp entries, `cavern` 5), G3 (`cavern` edge 0.0, `water` edge
ratio 0.48) and G4 (`water` slope delta 0.888). Root causes and the fix
locations are in `../VALIDATION.md` §3.2 and `../TROUBLESHOOTING.md`.

Refresh an archive after a meaningful run:

```bash
python3 validate_ppr_assets.py --out output_diff
cp validation_report.json docs/evidence/diffusion_validation_report.json
cp VALIDATION.md docs/evidence/diffusion_VALIDATION.md

python3 validate_ppr_assets.py --out output
cp validation_report.json docs/evidence/procedural_validation_report.json
cp VALIDATION.md docs/evidence/procedural_VALIDATION.md
```

Do not edit the archived reports by hand; they are evidence.
