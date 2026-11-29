# Extending the pipeline

> Historical provider documentation. For current authoring, see [Texture Forge](../README.md).

Every recipe below ends with the same definition of done: `ppr_generate.py` (or
the diffusion CLI) exits 0, `validate_ppr_assets.py` reports the expected gate
set, and the contact sheets still show the change. Never make a gate pass by
relaxing the gate — see [VALIDATION.md](VALIDATION.md) §4.

Before you start, run:

```bash
python3 ppr_generate.py && python3 validate_ppr_assets.py
```

and save that output. It is your baseline; you will compare against it.

---

## 1. Add a procedural material

**Files:** `pprlib/core.py`, `pprlib/sheets.py`, `ppr_generate.py`,
`pprlib/autotile.py` (only if it should be the transition source),
`analyze_reference.py` + `reference_spec.json` (if a reference crop exists).

1. Add a palette to `PALETTES` in `pprlib/core.py` (6–7 stops, dark → light).
2. Add a `MaterialSpec` to `MATERIAL_SPECS`:
   - `medium="pebble"` and `classes=[PebbleClass(...)]` for stone beds;
   - `medium="water"` or `"cavern"` for a dedicated renderer.
3. If the material emits, set `emissive="ore" | "crystal"` and `accent`; for
   wet materials set `wet_mask=True`. G7 constrains emissive coverage to
   `[0.001, 0.25]` for emitters and `≤ 0.006` for non-emitters.
4. Add the material to `MATERIAL_LABELS` in `pprlib/sheets.py` so the sheets
   render its name/description. The sheet material row iterates
   `MATERIAL_LABELS`, so an entry that is missing there silently disappears.
5. Add the material to `REF_MAP` in `ppr_generate.py` and in
   `pprdif/channels.py` **only if** `reference_spec.json` has a corresponding
   crop. The validator iterates `MATERIAL_SPECS`; without a `REF_MAP` entry,
   G3/G4 will compare against the wrong reference or KeyError.
6. If it needs reference measurements:
   ```bash
   # add a crop + statistics block in analyze_reference.py, then
   python3 analyze_reference.py
   ```
   This rewrites `reference_spec.json` and `ref_crops/`. Check the diff: the
   file is the contract for every gate.
7. Run:
   ```bash
   python3 ppr_generate.py
   python3 validate_ppr_assets.py
   ```
8. Inspect `output/materials/<new>/albedo.png`, the sheet card, and the
   per-material row in `VALIDATION.md` (contrast/edge/slope/ΔE/ramp/mean).

**Gotchas**

- The pebble forge is shared. Changing `_pebble_field`, `_bed_lighting` or
  `_bed_albedo` silently re-renders sediment, clay, dark_rock, metal_ore and
  crystal. Prefer per-spec fields or `spec.extra` knobs.
- Every added material increases the sheet width in section 1; the layout uses
  a fixed 168 px card and will overflow if you exceed 7 materials without
  changing the layout.
- `material_id` is a flat ID colour per material (not a scene map). The sheet's
  "Material ID Mask" card deliberately uses a composite `id_map_display`; do
  not "fix" the channel to be multicoloured.

---

## 2. Add a diffusion material

**Files:** `pprlib/core.py` (palette/spec), `pprdif/prompting.py`,
`pprdif/channels.py` (`REF_MAP`, roughness/topology tables),
`pprdif/schedule.py` (`MATERIALS`), `ppr_generate_diff.py` (defaults if
needed).

1. Add the palette + `MaterialSpec` as above. Stage A anchors img2img on the
   procedural renderer, so the procedural recipe must already look coherent.
2. Add a prompt. `pprdif/prompting.py` builds prompts deterministically from
   the spec entry (`build_prompt`, `build_prompts`); extend the material
   descriptor table there if the new material needs specific nouns.
3. Add `REF_MAP` in `pprdif/channels.py` so the closing loop knows which
   reference entry to match (luminance, edge, slope, palette).
4. Add roughness/topology defaults (`_ROUGH_BASE`, `_TOPO_GAIN`) if the
   material is not already covered.
5. Add the key to `MATERIALS` in `pprdif/schedule.py`. The scheduler fans out
   stage B per material; a missing key means no channels/tiles for it.
6. Test without a GPU first:
   ```bash
   python3 ppr_generate_diff.py --dry --quick
   python3 validate_ppr_assets.py --out output_diff
   ```
   `--dry` reuses the procedural `output/` albedos and exercises the whole
   channel/tile/bombing/sheet plumbing with no torch.
7. Then the real run (see [OPERATIONS.md](OPERATIONS.md)).

**Gotchas**

- Stage B jobs must remain torch-free and picklable (`functools.partial` of a
  module-level function, never a lambda).
- The diffusion variants and master are cached in `output_diff/cache/`; delete
  the cache when you change prompts or strengths, or you will validate stale
  images.
- The deterministic finishing step can rescue a weak generation, but it cannot
  invent structure. If the albedo has no material read, fix the prompt/anchor,
  not the finishing thresholds.

---

## 3. Add a lighting-support channel

**Files:** `pprlib/core.py`, `ppr_generate.py`, `pprdif/channels.py`,
`pprlib/sheets.py`, `validate_ppr_assets.py`, `docs/ARCHITECTURE.md` §3.1.

1. Produce the channel in `render_material` (float array, documented shape) and
   in `pprdif/channels.py::derive_channels`.
2. Append its name to `CHANNELS` in `pprlib/core.py`.
3. Save it in `ppr_generate.py` (the save loop) and in
   `pprdif/channels.py::save_channels`, using the established encoding
   (`to_u8` for colour/masks, `encode_gray` for scalar fields).
4. Add a `CHANNEL_LABELS` entry in `pprlib/sheets.py`. The channel row is
   width-driven (`(1400 - 9*6)//10`); an 11th channel requires re-laying out
   both sheets, and G11 asserts 10 channels in the manifest.
5. Add a gate or extend G7 if the channel has a non-degeneracy requirement
   (std/mean/coverage). Record the rule in `DESIGN_GATES.md`.
6. Update the manifest expectations in `validate_ppr_assets.py` (G11 checks
   `len(man["channels"]) == 10`).
7. Re-run both pipelines and both validations.

**Gotchas**

- The sheet card for a channel should come from the material that demonstrates
  it (`ppr_generate.py::sheet_channels`), not from sediment by default. The
  current mapping is: albedo/normal/height/ao/roughness → sediment,
  emissive → crystal, material_id → composite, wetness → sediment,
  fog → display cloud, transmittance → crystal.
- `material_id` is constant per material; a flat card is correct for the
  channel and wrong for the sheet. Keep the composite for the sheet.

---

## 4. Add or change a marching-squares case

**Files:** `pprlib/autotile.py`, `ppr_generate.py` (`TRANSITION_ORDER`,
`SHORT_NAMES`), `pprlib/sheets.py`, `validate_ppr_assets.py` (G8).

1. The bit convention is fixed: **TL=1, TR=2, BR=4, BL=8**. A case is the
   bilinear corner field thresholded at 0.5, perturbed by tapered fbm. If you
   add a new mask kind, implement it in `custom_mask`.
2. Add the key to `build_transition_atlas` (tiles + masks) and to
   `TRANSITION_ORDER` so both sheets display it.
3. Add names in `CASE_NAMES` / `SHORT_NAMES`.
4. Extend G8's expected key set and profile checks if the border convention
   changes. Complement pairs must remain exact `1 - mask`; do not introduce a
   separately rendered complement.
5. Re-run; G8 must stay 18/18 (or the new count) with complement error ≤0.004
   and perimeter error ≤0.01.

**Why the taper matters:** `edge_taper()` forces mask noise to zero at the
tile border. That is what makes each border a pure crossing between two corner
values, which is exactly what G8's perimeter test assumes. Dilating the mask or
blurring it without a wrap will break the profile.

---

## 5. Add an environment module

**Files:** `pprlib/scenes.py`, `pprlib/sheets.py` (`MODULE_LABELS`),
`validate_ppr_assets.py` (G10), `ppr_generate.py` (automatic via `MODULES`).

1. Write `def my_module(w=320, h=200, seed=...) -> np.ndarray` using the
   helpers (`base`, `rounded_mask`, `ellipse_mask`, `over`, `blend_tex`,
   `add_glow`, `shadow`, `pipe`, `plank`, `stone_rim`, `vignette`, `bloom`,
   `finish`, `rubble`).
2. Append the key to `MODULES` and add a label to `MODULE_LABELS`.
3. G10 requires: contrast > 0.22, dark fraction in (0.02, 0.75), warm-light
   fraction > 0.0005, edge density > 0.02. Use `add_glow` for the warm source
   and keep a genuinely dark cavity.
4. The sheet row is `(1400 - 6*8)//7` wide; an 8th module needs a layout change.

---

## 6. Add or change a contact-sheet section

**Files:** `pprlib/sheets.py`, `ppr_generate.py` (bundle), G11 in
`validate_ppr_assets.py`.

1. Add a `section(...)` bar and paste the new content.
2. Add any new bundle inputs in `ppr_generate.py`.
3. If you change the sheet dimensions or the section-bar layout, update G11
   and `DESIGN_GATES.md` together. G11 currently asserts **1448×1086** and
   **1024×768**, navy section-bar coverage **>2%** per sheet, and the manifest
   counts. The **six-bars-per-sheet** rule is a design intent checked visually,
   not by the gate.
4. The sheet must remain readable at 100%: the reference style is dense but
   every card has a header and a one-line description. Do not shrink type
   below 5 px.

---

## 7. Promote a measured family, or add a reference sheet

`reference_spec.json` already measures sheet 3's `muck`, `refined_carbon`,
`rusted_ore`, `halite`, `water_3` (plus zooms). To promote one into the
generated contract:

1. Add its palette ramp to `PALETTES` and a `MaterialSpec` to
   `MATERIAL_SPECS` (start with `medium="pebble"` or a dedicated renderer).
2. Add `REF_MAP` entries in `ppr_generate.py` and `pprdif/channels.py`
   pointing at the existing spec keys (e.g. `"muck": "muck"`).
3. Add the sheet label in `pprlib/sheets.py` and, for the diffusion backend,
   the key in `pprdif/schedule.py::MATERIALS` and a prompt descriptor.
4. Expect the material row on both contact sheets to exceed the current
   7-card width; re-lay out section 1 (and G11/manifest counts) with the new
   total.

### Add a new reference sheet (fifth document)

**Files:** `analyze_reference.py`, `reference_spec.json`, `ref_crops/`,
`pprdif/channels.py` (`REF_MAP`), `DESIGN_GATES.md`.

1. Add the image path and crop definitions in `analyze_reference.py`, with a
   unique key namespace (`s4_*`) so it cannot collide with existing keys.
2. Run `python3 analyze_reference.py` and inspect the new blocks.
3. Add `REF_MAP` entries for any material whose reference target should now
   come from the new sheet.
4. Record new requirements in `DESIGN_GATES.md` §1 and new gates in §2.

**Known trap:** sheet-2 keys in `reference_spec.json` have previously
clobbered same-name sheet-1 keys because both used the material name. Use a
sheet prefix for every new measurement, and check `reference_spec.json` for
duplicate keys after regeneration. (This is documented in `CHANGES_PPR.md`.)

---

## 8. Change a gate threshold

Only when the *reference measurement* changed, not to make a failing asset
pass.

1. Re-measure the reference crop (`analyze_reference.py`) and show the new
   target.
2. Explain in `DESIGN_GATES.md` why the old threshold no longer describes the
   reference.
3. Update `validate_ppr_assets.py` and re-run both pipelines.
4. Update `VALIDATION.md`/[VALIDATION.md](VALIDATION.md) status tables.

If you cannot state the reference measurement that justifies the change, the
threshold stays.

---

## 9. Definition of done for any extension

```bash
python3 ppr_generate.py
python3 validate_ppr_assets.py --out output

python3 ppr_generate_diff.py --dry --quick          # plumbing only
python3 validate_ppr_assets.py --out output_diff

python3 tests/run_tests.py
```

- No new gate failures relative to the baseline.
- The sheets visually show the new material/channel/module.
- The manifest counts match the new asset set.
- `docs/ARCHITECTURE.md` contracts are updated if a return shape changed.
- You recorded the exact command output in the change description.
