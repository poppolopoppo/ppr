# Background Regeneration and Catmull-Rom Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Regenerate the 12 backdrop textures at 1024² with readable geology, widen their authored value range to B, and replace the four-tap B-spline magnification with nine-tap Catmull-Rom.

**Architecture:** Forge gains a backdrop-only cohort path and 1024 generation; authored stencils and calibration are re-derived from the new geology; the grid background shader swaps its four-tap cardinal reconstruction for a nine-tap Catmull-Rom; publish accepts a generation report instead of per-texture hash rows.

**Tech Stack:** Python 3.10+ (Forge, SDXL-Turbo, NumPy/Pillow), Slang (`grid_background.slang`), C++23 test harness, BC7 DDS cook.

**Spec:** `docs/superpowers/specs/2026-11-30-background-regeneration-design.md`

## Global Constraints

- Backdrops stay exactly grayscale: one luminance value in all three channels, no colour cast.
- 1024² source, 11 mips. Do not produce 2048.
- Luminance curve B: preserve each layer's p50, span `clamp(2 × old span, 24, 56)` codes, clamp 112–184.
- Nine-tap Catmull-Rom; RGB clamp ≥ 0, alpha clamp [0,1], fade to mip filtering above one texel/pixel.
- Byte-identical repeat runs: same seed, model profile, steps, guidance and inputs.
- Determinism, QA and publish keep the candidate-bound, fail-closed contract.
- No terrain texture, material, lighting or layer-order changes.
- Forge commands run from the checkout root with `tools/texture-forge/.venv/bin/forge` and `PYTHONDONTWRITEBYTECODE=1`.

## Review Focus

- A 1024 RGB paired with a 512 stencil, or vice versa, must fail loudly rather than produce a spliced image (Task 1 test).
- The 1024 wrap seam must stay invisible; the generation and stencil resize stay toroidal (Task 5 seam check).
- Catmull-Rom overshoot must not produce negative radiance or alpha > 1 on hard silhouettes (Task 6 test).
- SDXL-Turbo at 1024 on 8 GB must fail visibly (OOM/quality gate), never silently fall back to 512 (Task 8 feasibility step).
- Published backdrop bytes must be covered by the generation report; a changed or missing report fails closed (Task 7 test).

---

### Task 1: 1024 backdrop size plumbing

**Files:**
- Modify: `tools/texture-forge/forge/anchors.py` (`background_rgb`)
- Modify: `tools/texture-forge/forge/channels/albedo.py` (`background_rgba`)
- Modify: `tools/texture-forge/forge/run.py` (`_special_texture`)
- Test: `tools/texture-forge/tests/test_channels.py`

**Interfaces:**
- Produces: `BACKGROUND_SIZE: int = 1024` in `forge.anchors`.
- Produces: `background_rgb(sampler, name: str, seed: int, *, steps: int, guidance: float, size: int = BACKGROUND_SIZE) -> np.ndarray`.
- Produces: `background_rgba(rgb: np.ndarray, stencil: Path, luminance: tuple[float, ...], *, size: int, feather: bool = False) -> np.ndarray`.

- [ ] **Step 1: Update the failing tests**

In `test_channels.py`, replace the 512 fixtures with `size=1024` images and stencils, and add:

```python
def test_background_rejects_a_mismatched_size(tmp_path):
    stencil = tmp_path / "alpha.png"
    Image.fromarray(np.full((1024, 1024), 255, np.uint8), "L").save(stencil)
    with pytest.raises(ValueError, match="expected 1024"):
        background_rgba(np.zeros((512, 512, 3), np.uint8), stencil,
                        (0.4,) * 7, size=1024)
```

Also assert the returned alpha equals the wrapped-resized stencil at 1024.

- [ ] **Step 2: Run to see it fail**

Run: `cd tools/texture-forge && .venv/bin/python -m pytest tests/test_channels.py -k background -q`
Expected: FAIL on the missing `size` parameter.

- [ ] **Step 3: Implement**

Add `BACKGROUND_SIZE = 1024` and pass `size` to `txt2img`. In `background_rgba`, require `rgb.shape == (size, size, 3)`, open the stencil, `_wrap_resize(np.asarray(image), size, Image.Resampling.BICUBIC)`, and attach that alpha. Pass `size=BACKGROUND_SIZE` from `_special_texture`.

- [ ] **Step 4: Run the tests**

Run: `cd tools/texture-forge && .venv/bin/python -m pytest tests/test_channels.py -q`
Expected: PASS.

- [ ] **Step 5: Commit**

```bash
git add tools/texture-forge/forge/anchors.py tools/texture-forge/forge/channels/albedo.py tools/texture-forge/forge/run.py tools/texture-forge/tests/test_channels.py
git commit -m "feat(texture-forge): generate backdrops at 1024"
```

---

### Task 2: Geology prompts

**Files:**
- Modify: `tools/texture-forge/forge/anchors.py` (`BACKGROUND_PROMPT_PREFIX`, `BACKGROUND_LAYERS`, `BACKGROUND_NEGATIVE`)
- Test: `tools/texture-forge/tests/test_channels.py`

**Interfaces:**
- Produces: `_background_prompt(name: str) -> str` unchanged; all 12 stems resolvable.

- [ ] **Step 1: Write the failing test**

```python
def test_every_background_prompt_names_geology():
    from forge.anchors import BACKGROUND_LAYERS, _background_prompt
    assert len(BACKGROUND_LAYERS) == 12
    for stem in BACKGROUND_LAYERS:
        text = _background_prompt(f"background_{stem}").lower()
        assert "abstract" not in text
        assert any(word in text for word in ("strata", "shelf", "outcrop", "rock face"))
```

- [ ] **Step 2: Run to see it fail**

Run: `cd tools/texture-forge && .venv/bin/python -m pytest tests/test_channels.py -k geology -q`
Expected: FAIL on `abstract` in the prefix.

- [ ] **Step 3: Rewrite the prompts**

Prefix: `"Seamless repeating grayscale game backdrop, pale neutral values, matte diffuse tone, readable mineral geology, flat even illumination, no colour cast, structure continuing across the tile."`

Frontier drafts (keep `hollows_*` concave and `lighting_showcase_*` quieter, same geology words):
- distant: `"Distant sedimentary wall seen through haze, broad horizontal strata bands with erosion channels, low contrast, no single focal object."`
- caverns: `"Receding stratified shelves and broken ledges at several depths, deep crevice shadows between shelves, a few rounded rubble piles."`
- formations: `"Chunky eroded rock outcrops and rubble fans, angular broken ledges, sparse stone debris, readable silhouettes against pale haze."`
- backwall: `"Near rock face with visible strata, fractured slabs, drill scars, small crystal pockets, matte stone."`

Negative: delete `stalactites`, `boulders`; keep `horizon`, `landscape`, `tunnel entrance`, colour, lighting, text and frame bans.

- [ ] **Step 4: Run the tests**

Run: `cd tools/texture-forge && .venv/bin/python -m pytest tests/test_channels.py -q`
Expected: PASS.

- [ ] **Step 5: Commit**

```bash
git add tools/texture-forge/forge/anchors.py tools/texture-forge/tests/test_channels.py
git commit -m "feat(texture-forge): author geological backdrop prompts"
```

---

### Task 3: Luminance curve B

**Files:**
- Modify: `tools/texture-forge/authoring/structure/calibration.toml` (`[background_luminance]`)
- Test: `tools/texture-forge/tests/test_structure_inputs.py`

**Interfaces:**
- Consumes: the rule `span = clamp(2 × old span, 24, 56)`, p50 preserved, clamp 112–184.
- Produces: twelve seven-value curves used by `background_rgba`.

- [ ] **Step 1: Update the pinned test**

Replace the authored codes pinned in `test_background_and_terrain_calibration_is_complete` with:

```python
authored = {
    "background_frontier_distant": [142, 147, 153, 158, 163, 169, 174],
    "background_frontier_caverns": [129, 137, 145, 153, 161, 169, 177],
    "background_hollows_formations": [116, 125, 135, 144, 153, 163, 172],
    "background_lighting_showcase_backwall": [135, 142, 148, 155, 162, 168, 175],
}
```

Add the property check: `24 <= codes[-1] - codes[0] <= 56` and every code in 112–184.

- [ ] **Step 2: Run to see it fail**

Run: `cd tools/texture-forge && .venv/bin/python -m pytest tests/test_structure_inputs.py -q`
Expected: FAIL on the old codes.

- [ ] **Step 3: Write the twelve curves**

Use the exact arrays below (already derived from the rule):

```
background_frontier_distant = [0.556862745, 0.576470588, 0.600000000, 0.619607843, 0.639215686, 0.662745098, 0.682352941]
background_hollows_distant = [0.541176471, 0.560784314, 0.584313725, 0.603921569, 0.623529412, 0.647058824, 0.666666667]
background_lighting_showcase_distant = [0.584313725, 0.600000000, 0.615686275, 0.631372549, 0.647058824, 0.662745098, 0.678431373]
background_frontier_caverns = [0.505882353, 0.537254902, 0.568627451, 0.600000000, 0.631372549, 0.662745098, 0.694117647]
background_hollows_caverns = [0.490196078, 0.521568627, 0.552941176, 0.584313725, 0.615686275, 0.647058824, 0.678431373]
background_lighting_showcase_caverns = [0.576470588, 0.592156863, 0.607843137, 0.623529412, 0.639215686, 0.654901961, 0.670588235]
background_frontier_formations = [0.470588235, 0.505882353, 0.545098039, 0.580392157, 0.615686275, 0.654901961, 0.690196078]
background_hollows_formations = [0.454901961, 0.490196078, 0.529411765, 0.564705882, 0.600000000, 0.639215686, 0.674509804]
background_lighting_showcase_formations = [0.545098039, 0.568627451, 0.592156863, 0.615686275, 0.639215686, 0.662745098, 0.686274510]
background_frontier_backwall = [0.454901961, 0.490196078, 0.529411765, 0.564705882, 0.600000000, 0.639215686, 0.674509804]
background_hollows_backwall = [0.443137255, 0.478431373, 0.517647059, 0.552941176, 0.588235294, 0.627450980, 0.662745098]
background_lighting_showcase_backwall = [0.529411765, 0.556862745, 0.580392157, 0.607843137, 0.635294118, 0.658823529, 0.686274510]
```

- [ ] **Step 4: Run the tests**

Run: `cd tools/texture-forge && .venv/bin/python -m pytest tests/test_structure_inputs.py -q`
Expected: PASS.

- [ ] **Step 5: Commit**

```bash
git add tools/texture-forge/authoring/structure/calibration.toml tools/texture-forge/tests/test_structure_inputs.py
git commit -m "tune(texture-forge): widen backdrop luminance to curve B"
```

---

### Task 4: Backdrop-only cohort selection

**Files:**
- Modify: `tools/texture-forge/forge/cli.py` (`generate`, `cook`, `validate`, `all`)
- Modify: `tools/texture-forge/forge/run.py` (`generate_run`, `_groups`)
- Modify: `tools/texture-forge/forge/qa/report.py` (`_bindings`, `render`)
- Test: `tools/texture-forge/tests/test_cli.py`, `tests/test_gates.py`

**Interfaces:**
- Produces: `--background STEM` (repeatable) on `generate`, `cook`, `validate`, `all`.
- Produces: `generate_run(..., backgrounds: list[str] = [])`, `_background_bindings(catalogue, names) -> dict[str, Binding]`.
- Produces: `_bindings(catalogue, materials, backgrounds=())` and `render(..., backgrounds=())`.

- [ ] **Step 1: Write the failing test**

Using the fixture pack, assert that `forge generate --background background_frontier_distant` selects exactly that binding, and that `render(..., backgrounds=("background_frontier_distant",))` reports `expected == 1`.

- [ ] **Step 2: Run to see it fail**

Run: `cd tools/texture-forge && .venv/bin/python -m pytest tests/test_cli.py -k background -q`
Expected: FAIL on the unknown argument.

- [ ] **Step 3: Implement**

Backgrounds are `catalogue.textures` whose stem starts with `background_` and whose role is `colour`. When `backgrounds` is non-empty, emit only those bindings and skip `_groups`. Thread the selection through cook and validate; scope the QA inventory to the selected keys.

- [ ] **Step 4: Run the tests**

Run: `cd tools/texture-forge && .venv/bin/python -m pytest tests/test_cli.py tests/test_gates.py -q`
Expected: PASS.

- [ ] **Step 5: Commit**

```bash
git add tools/texture-forge/forge/cli.py tools/texture-forge/forge/run.py tools/texture-forge/forge/qa/report.py tools/texture-forge/tests
git commit -m "feat(texture-forge): select a backdrop-only cohort"
```

---

### Task 5: Derived 1024 stencils

**Files:**
- Modify: `tools/texture-forge/forge/channels/albedo.py` (add `derive_background_stencil`)
- Create: `tools/texture-forge/scripts/derive_background_stencils.py`
- Modify: `tools/texture-forge/authoring/structure/backgrounds/*.png` (12 stencils, 1024²)
- Test: `tools/texture-forge/tests/test_channels.py`, `tests/test_structure_inputs.py`, `tests/test_periodicity.py`

**Interfaces:**
- Produces: `derive_background_stencil(field: np.ndarray, *, coverage: float, level: int) -> np.ndarray` returning uint8 `(size, size)` with values `{0, level}`.
- Consumes: generated raw 1024 luminance PNGs (Task 4 selector) and the shipped 512 stencil's coverage `mean(alpha)/level` and level.

- [ ] **Step 1: Write the failing test**

```python
def test_derived_stencil_is_two_level_and_keeps_coverage():
    field = np.tile(np.linspace(0, 1, 256, endpoint=False), (256, 1))
    stencil = derive_background_stencil(field, coverage=0.25, level=204)
    assert stencil.shape == (256, 256)
    assert set(np.unique(stencil)) == {0, 204}
    assert np.count_nonzero(stencil) / stencil.size == pytest.approx(0.25, abs=0.01)
```

- [ ] **Step 2: Run to see it fail**

Run: `cd tools/texture-forge && .venv/bin/python -m pytest tests/test_channels.py -k stencil -q`
Expected: FAIL on the missing import.

- [ ] **Step 3: Implement the helper and the one-off script**

Threshold at `np.quantile(field, 1.0 - coverage)`; write `level` where `field >= threshold`. The script reads `--raw-dir` PNGs (from `forge generate --background ... --save-raw`) and the shipped stencils, writes 1024 stencils under `--structure`, and prints the old/new coverage per stem. Run it once for the 12 and commit the stencils.

- [ ] **Step 4: Update the structure test and run**

Change `test_authoring_contains_only_structure_inputs_with_pinned_pixels` to expect `(1024, 1024)`, the same extrema, new pinned pixels and the same coverage bands. Run:

`cd tools/texture-forge && .venv/bin/python -m pytest tests/test_structure_inputs.py tests/test_channels.py tests/test_periodicity.py -q`
Expected: PASS, including the wrapped-seam checks.

- [ ] **Step 5: Commit**

```bash
git add tools/texture-forge/forge/channels/albedo.py tools/texture-forge/scripts/derive_background_stencils.py tools/texture-forge/authoring/structure/backgrounds tools/texture-forge/tests
git commit -m "feat(texture-forge): derive 1024 geological backdrop stencils"
```

---

### Task 6: Nine-tap Catmull-Rom magnification

**Files:**
- Modify: `assets/shaders/grid_background.slang` (`sampleBackground`)
- Modify: `lib/engine/tests/asset/Asset.Render.Gates.Tests.cpp` (background magnification test)
- Test: the renamed gate test

**Interfaces:**
- Consumes: `SampleLevel` on the linear-wrap sampler and the existing footprint fade.
- Produces: `float4 sampleBackground(...)` unchanged in signature; reconstruction is Catmull-Rom.

- [ ] **Step 1: Update the gate test first**

Rename `background_magnification_matches_wrapped_cubic_reference` to `..._matches_wrapped_catmull_rom_reference`; replace `basis` with:

```cpp
const double d = std::abs(distance);
if (d < 1.0) return ((1.5 * d - 2.5) * d * d + 1.0);
return d < 2.0 ? (((-0.5 * d + 2.5) * d - 4.0) * d + 2.0) : 0.0;
```

- [ ] **Step 2: Run to see it fail**

Run the asset test filter for `background_magnification` from `out/build/clang-rel/game`.
Expected: FAIL against the current B-spline shader.

- [ ] **Step 3: Implement the shader**

Replace the pair-mass reconstruction with three taps per axis: left texel, the interpolated middle pair at `w12 = w1+w2` / `w2/w12`, and the right texel, weighted by the outer products of `w0`, `w12`, `w3`. Guard `w12 == 0`, clamp RGB to ≥ 0 and alpha to [0,1], and keep the existing `footprint >= 1.0` fade to `SampleGrad`.

- [ ] **Step 4: Run the test and the material suite**

Run the gate filter, then `app/world_lighting_material/` from the app test binary. Add assertions in the gate test that every sampled RGB channel is ≥ 0 and every alpha is within [0,1] across the magnified footprint.
Expected: PASS. The constant-texture receiver assertions are unchanged because the weights sum to one.

- [ ] **Step 5: Commit**

```bash
git add assets/shaders/grid_background.slang lib/engine/tests/asset/Asset.Render.Gates.Tests.cpp
git commit -m "feat(background): reconstruct magnified layers with Catmull-Rom"
```

---

### Task 7: Generation report approval path

**Files:**
- Modify: `tools/texture-forge/forge/qa/report.py` (`verify_exception` neighbour, new `verify_generation_report`)
- Modify: `tools/texture-forge/forge/cli.py` (`publish`, `validate`)
- Test: `tools/texture-forge/tests/test_publish.py`

**Interfaces:**
- Produces: `verify_generation_report(path: Path, candidate: Publication, result: dict) -> dict` with schema:

```json
{
  "schema_version": 1,
  "kind": "generation-report",
  "cohort": "background",
  "assets": ["background_frontier_distant", "..."],
  "generator": {"seed": 11, "model_profile": "turbo", "recipe_sha256": "..."},
  "inventory": {"expected": 12, "measured": 12},
  "measurements": {"..." : "per-gate aggregate"},
  "report_sha256": "..."
}
```

- Produces: `--generation-report` on `validate` and `publish`, mutually exclusive with `--exception`.

- [ ] **Step 1: Write the failing tests**

1. A report covering the 12 candidate assets is accepted.
2. A report missing one asset fails `publish`.
3. A report with a mismatched `generator.recipe_sha256` fails.
4. A changed DDS after validation fails.

- [ ] **Step 2: Run to see it fail**

Run: `cd tools/texture-forge && .venv/bin/python -m pytest tests/test_publish.py -k generation -q`
Expected: FAIL on the unknown flag.

- [ ] **Step 3: Implement**

Write the report once for the cohort, hash it, and validate cohort identity, asset coverage, inventory counts and generator identity. Keep the legacy `--exception` path for non-backdrop work. `publish` accepts exactly one approval source.

- [ ] **Step 4: Run the tests**

Run: `cd tools/texture-forge && .venv/bin/python -m pytest tests/test_publish.py tests/test_gates.py -q`
Expected: PASS.

- [ ] **Step 5: Commit**

```bash
git add tools/texture-forge/forge/qa/report.py tools/texture-forge/forge/cli.py tools/texture-forge/tests
git commit -m "feat(texture-forge): approve backdrop cohorts with a generation report"
```

---

### Task 8: Regenerate, validate and publish

**Files:**
- Modify: `assets/worldgen/default/textures/background_*.dds` (12 files)
- Modify: `tools/texture-forge/docs/evidence/2026-11-30-generation-report.md` (new record)
- Test: repeat-run byte identity, QA report, `--validate-worldgen`

**Interfaces:**
- Consumes: Tasks 1–7.
- Produces: 12 published 1024² DDS, 11 mips, and a generation report bound to their bytes.

- [ ] **Step 1: Feasibility gate**

Generate one backdrop at 1024 on this host. Expected: one 1024 PNG, no OOM, no duplicated motif. If it OOMs or duplicates, stop and report; do not drop to 512.

- [ ] **Step 2: Generate, derive stencils, generate again, pack and cook**

Run `forge generate --background ... --save-raw`, derive the stencils (Task 5), then run the final generate/pack/cook for the 12. Record the seed, profile and `generation.json`.

- [ ] **Step 3: Repeat for byte identity**

Run the whole cohort into a fresh directory with the same seed and inputs; `diff -r` generated, packed and cooked. Expected: identical.

- [ ] **Step 4: Validate and publish**

Run `forge validate` with the 12-asset inventory, write the generation report, then `forge publish --qa-report ... --generation-report ...`. Expected: 12 DDS installed, report accepted.

- [ ] **Step 5: Engine closure and captures**

Run `app.game --validate-worldgen --worldgen-profile=frontier`; expected `177 textures prepared` with no failure. Capture the opening camera and a close play view at the new periods and fog; confirm the seams, the geology silhouettes and the Catmull-Rom magnification.

- [ ] **Step 6: Commit**

```bash
git add assets/worldgen/default/textures/background_*.dds tools/texture-forge/docs/evidence/2026-11-30-generation-report.md
git commit -m "assets: publish the 1024 geological backdrops"
```
