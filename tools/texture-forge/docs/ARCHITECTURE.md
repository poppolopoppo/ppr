# Architecture

> Historical provider documentation. For current authoring, see [Texture Forge](../README.md).

## 1. Two synthesis backends, one contract

```
                    reference_spec.json  (measured targets)
                              │
        ┌─────────────────────┴─────────────────────┐
        │                                           │
 ppr_generate.py                            ppr_generate_diff.py
 (procedural synthesis)                     (diffusion synthesis)
        │                                           │
        ▼                                           ▼
 pprlib/core.py  ── albedo ──►        pprdif/sampler.py (SDXL img2img)
        │                                           │
        │                                           ▼
        │                                  pprdif/channels.py
        │                                  seam blend → luminance match →
        │                                  palette snap → spectrum refine
        │                                           │
        └───────────────┬───────────────────────────┘
                        ▼
        shared chassis (synthesis-agnostic)
        pprlib/autotile.py   masks + RGBA cut + demo map
        pprlib/bombing.py    variants, naive vs bombed
        pprlib/scenes.py     7 environment modules
        pprlib/sheets.py     two contact sheets
        pprlib/quality.py    palette ΔE22, edge, spectrum, autocorr
                        │
                        ▼
        validate_ppr_assets.py  → G1–G11 + QA strip
```

The important invariant: **the diffusion pipeline does not fork the asset
contract**. It produces the same 7 materials × 10 channels, 4 variants, 18
tiles, 4 bombing surfaces, 7 modules, two 1448×1086 / 1024×768 sheets, and a
manifest with the same keys. Everything downstream of albedo is shared code
(or a parallel implementation that writes identical filenames).

## 2. Repository map

| Path | Owns | Public entry points |
|---|---|---|
| `pprlib/core.py` | Palettes, material recipes, procedural renderers, 10-channel derivation, image encoders, `water_display`, `_tuft` pile shapes | `render_material`, `CHANNELS`, `MATERIAL_SPECS`, `PALETTES`, `MATERIAL_IDS`, `to_u8`, `encode_normal`, `encode_gray`, `fbm`, `wrap_blur`, `wrap_gauss`, `sobel_wrap` |
| `pprlib/autotile.py` | Corner-bit masks, 16 cases + bridge + blob, RGBA pile cuts, demo map, atlas preview | `build_transition_atlas`, `build_demo_map`, `display_atlas`, `case_mask`, `custom_mask`, `CASE_NAMES` |
| `pprlib/bombing.py` | 4-variant library, rotation/mirroring, macro tint, naive vs bombed comparison | `build_bombing` |
| `pprlib/scenes.py` | Seven 320×200 environment modules built from the material textures | `MODULES`, `render_module` |
| `pprlib/sheets.py` | Sheet 1 (1448×1086) and sheet 2 (1024×768) layouts, palette chips, pile cards, channel cards | `build_sheet1`, `build_sheet2`, `MODULE_LABELS` |
| `pprlib/quality.py` | The measurement vocabulary used by gates and `--iterate` | `measure`, `palette_report`, `spectrum_slope`, `autocorr_peak`, `style_score`, `load_spec` |
| `ppr_generate.py` | Procedural driver: writes the whole `output/` tree, display cards, palette chips, material-ID map, both sheets, `manifest.json` | `python3 ppr_generate.py` |
| `pprdif/` | Diffusion rebuild: model context, seamless sampler, prompts, deterministic channel finishing, tiles/bombing glue, two-stage scheduler | `ppr_generate_diff.py` |
| `ppr_generate_diff.py` | Diffusion CLI and orchestrator entry | `python3 ppr_generate_diff.py [--dry] [--quick] ...` |
| `ppr_export_stylized.py` | Stylized pack builder: 63 materials × 10 channels, vein ores, gem solids, aug + finishing (not merely an export step) | `.venv/bin/python ppr_export_stylized.py [--no-gpu]` |
| `validate_ppr_assets.py` | G1–G11, per-channel evidence, per-material match table, QA strip, `validation_report.json`, `VALIDATION.md` | `python3 validate_ppr_assets.py [--out DIR]` |
| `analyze_reference.py` | Re-measures the reference sheets into `reference_spec.json` and `ref_crops/` | `python3 analyze_reference.py` |
| `tests/` | Standalone regression functions for shading inversion, channel profiles, surfaces, height adoption | `python3 tests/run_tests.py` |
| `DESIGN_GATES.md` | The human-readable derivation of the gates and why G1 is a percentile test | — |

## 3. Data contracts

### 3.1 `render_material(name, size=512, seed=1, params=None) -> dict`

Returns float arrays in `[0, 1]` unless noted:

| Key | Shape | Meaning |
|---|---|---|
| `albedo` | `(H, W, 3)` | Base colour, already lit/baked |
| `normal` | `(H, W, 3)` | Unit vectors in `[-1, 1]`; encode with `encode_normal` |
| `emissive` | `(H, W, 3)` | Emissive radiance; zero for non-emissive materials |
| `height` | `(H, W)` | Arbitrary units; encode with `encode_gray` |
| `ao` | `(H, W)` | `[0, 1]`, 1 = unoccluded |
| `roughness` | `(H, W)` | `[0, 1]`; encode with `encode_gray` |
| `material_id` | `(H, W, 3)` | Constant ID colour from `MATERIAL_IDS` |
| `wetness` | `(H, W)` | Fluid/pooling mask |
| `fog` | `(H, W)` | Participating-media density |
| `transmittance` | `(H, W)` | Subsurface/bleed support |
| `mask` | `(H, W)` | Coverage (1 for full materials) |
| `meta` | `dict` | name, size, seed, palette, params |

The **encoding at save time is part of the contract**: colour and masks use
`to_u8`, normals use `encode_normal` (tangent-space remap), height/roughness
use per-image `encode_gray` normalisation. The validator re-measures the PNGs,
not the in-memory arrays.

### 3.2 Material recipes

`MATERIAL_SPECS` is the single source of truth for the seven materials. A
`MaterialSpec` selects one of three renderers via `medium`:

- `"pebble"` → `_pebble_field` + `_bed_lighting` + `_bed_albedo`, optionally
  followed by `add_ore_flecks` (`emissive="ore"`) or `add_crystals`
  (`emissive="crystal"`).
- `"water"` → `_render_water` (Voronoi foam network, periodic).
- `"cavern"` → `_render_cavern` (soft rock masses over a void).

Per-material knobs live on the dataclass (`ambient`, `diffuse`, `specular`,
`shininess`, `normal_strength`, `roughness_base/var`, `crack_gain`, `strata`,
`rim_*`, `exposure`, `fog_gain`, `transmittance_gain`, `wet_mask`) plus an open
`extra: dict` used by the media renderers for tuning knobs. Knobs read from
`extra` today:

- water: `w_rim`, `w_dark`, `w_mid`, `w_deep`
- cavern: `cav_contour`, `cav_clusters`, `cav_fine`, `cav_s1`, `cav_b1`,
  `cav_s2`, `cav_b2`

`PALETTES` holds the in-game ramps (6–7 hex stops per material). `MATERIAL_IDS`
holds one flat ID colour per material. Changing either changes G2/G7
behaviour and the sheets.

### 3.3 Transition atlas

`build_transition_atlas(material, size, seed)` returns:

```
{
  "tiles": {key: {"rgba", "mask", "pc", "height", "normal", "mat"}},
  "masks": {key: (H,W) float},
  "size": int,
  "material": str
}
```

- Keys: `case_00`..`case_15`, `bridge`, `blob`.
- Corner bits: **TL=1, TR=2, BR=4, BL=8** (not edge bits).
- `case_b` for `b >= 8` is generated as `1 - mask(b ^ 15)`, so complementary
  pairs are exact by construction. G8 checks this.
- `rgba[..., 3] == mask`; the display compositing uses that alpha.
- Mask perturbations are tapered to zero on the tile border (`edge_taper`),
  which is what keeps the border profile a pure marching-squares crossing and
  satisfies G8's corner/profile checks.

### 3.4 Bombing

`build_bombing(material, tile, grid, seed)` returns
`{"variants": [4 arrays], "naive": array, "target": array}`. Naive = the same
tile repeated, target = per-cell variant selection + rotation/mirror + macro
tint/hue + secondary clusters. G9 requires the naive autocorrelation peak
≥ 0.60 and the bombed peak ≤ 0.55, plus 4 distinct variants.

### 3.5 Modules and sheets

- `MODULES` is the ordered list of seven scene keys; `render_module(key, w, h,
  seed)` returns an RGB float array.
- `build_sheet1(bundle, path)` / `build_sheet2(bundle, path)` consume the
  driver's bundle. The bundle keys used by the layouts are: `materials[*].card`
  (wide isolated pile / water crest / cavern fill), `materials[*].detail`,
  `channels` (the 10 sheet cards), `palette_chips` (3 rows: 5 warm, 5 water,
  4 crystal), `atlas`, `transition_names`, `transition_names_short`,
  `bombing`, montages, `modules`, `banner1`, `banner2`, `sediment_strip`,
  `sediment_closeups`, `gate_line`.
- Sheets are intentionally asymmetric: sheet 1 mirrors the overview sheet;
  sheet 2 is the sediment deep-dive with a torn strip and macro close-ups.

### 3.6 Diffusion pipeline contracts

- Stage A produces 5 images per material: 4 variants in
  `output_diff/variants/<m>/variant_k.png` and the master albedo in
  `output_diff/cache/<m>_master.png`.
- Stage B (`pprdif/channels.py::derive_channels`) returns the exact same
  channel dict as `render_material` (plus `meta.source = "diffusion"`), so
  `save_channels` writes the same ten filenames.
- `ppr_generate_diff.py` writes `output_diff/manifest_diff.json`
  with an added `diffusion` block (mode, model, steps, guidance, img2img
  strength, per-material stage-A seconds, channel stats).
- Stage B worker functions (`pprdif/stage_b.py`) must stay **torch-free**:
  they run in a `ProcessPoolExecutor`. Only stage A touches torch.
- The GPU stage and CPU stage overlap per material; the scheduler is in
  `pprdif/schedule.py::run_pipeline`.

## 4. Control flow (procedural)

1. `ppr_generate.py` parses `--size/--tile/--seed/--out/--quick/--iterate`.
2. For each material: render the 10 channels, write them, render 4 variants,
   build display cards (`card`, `detail`), collect sheet channels.
3. Build the transition atlas from sediment; write 18 RGBA tiles + masks +
   preview + demo map.
4. Build bombing surfaces.
5. Render seven modules.
6. Build the sediment strip and close-ups for sheet 2.
7. Compose both sheets (the gate line is read from the previous
   `validation_report.json`; run generate → validate to display the new line).
8. Write `manifest.json`.

## 5. Where accuracy comes from

- `reference_spec.json` is the measured source of truth: per-material
  contrast, edge density, spectral slope, mean colour, palette behaviour, plus
  per-channel reference stats. It is generated by `analyze_reference.py` from
  `ref_crops/`.
- It currently records **three sheets** (`PPR_env.png`, `PPR_env2.jpg`,
  `PPR_env3.jpg`) and **21 named entries**: the seven core materials plus
  sediment strip/details and the sheet-3 families (`muck`,
  `refined_carbon`, `rusted_ore`, `halite`, `water_3` and their zooms).
  Only the seven core materials are synthesized by the current contract;
  the rest are measured extension targets (see EXTENDING §7).
- Every visual/gate requirement is traceable to `DESIGN_GATES.md` §1.
- The diffusion backend closes gates *deterministically after synthesis* in
  `pprdif/channels.py` (seam blend → luminance percentiles → palette snap →
  spectral style refine → palette entry boost). This is deliberate: the
  generative model supplies material credibility; the finishing step owns the
  contract.
