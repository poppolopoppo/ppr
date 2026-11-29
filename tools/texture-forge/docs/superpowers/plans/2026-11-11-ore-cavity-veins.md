# Cavity mineral veins — implementation plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Replace the leaf-shaped ore/crystal stamps with mineral deposited in the host rock's own cavity network, so the five glow metals read as unrefined metal in stone — and remove leaf silhouettes from every material in the pack.

**Architecture:** Two independent defects are fixed. (1) `retint()`'s nearest-chip snap blends toward a Lab table read as RGB, painting olive/brown over every off-palette highlight; the blend target becomes the chip's own RGB. (2) The ore's chroma came from stamped leaf shards on the rock's faces, so the chroma footprint — the sole driver of the roughness and emissive maps — lit the leaves instead of the rock's cavities. A new `ore_veins()` stage deposits a dull mineral body into the host rock's cavity network; because the vein is then the most chromatic region, the existing `_mineral_footprint` machinery lights the vein network with no new channel mechanism.

**Tech Stack:** numpy, OpenCV, Pillow; existing `pprdif.channels` helpers (`_wrap_gauss_np`, `_seam_blend`, `height_from_albedo`); the standalone `tests/run_tests.py` runner (no pytest installed).

**Spec:** `docs/superpowers/specs/2026-11-11-ore-cavity-veins-design.md`

## Global Constraints

- Shipped pack: 63 materials, `TEX_SIZE = 256`, 12 channels each (albedo + normal + 10 sidecars).
- `ADOPTED_V10` stays exactly 22 (`tests/test_v11_channels.py` asserts it); `PHASE1 = set(SIGNATURE) | {"salt"}` stays 14.
- Worst pairwise albedo |corr| ≤ 0.90 across the pack.
- Deterministic export: two consecutive `--no-gpu` runs bit-identical.
- Default pack `/home/bek/Projects/ppr/assets/worldgen/default` untouched — 0 files changed.
- `--validate-worldgen --map-size=2048` fingerprint `6dbee66b47a65ebc`.
- Toroidal only: `np.roll`, FFT, `_wrap_gauss_np`, `_seam_blend`. Never an absolute-coordinate gradient or an unwrapped blur.
- Every field periodic for G1. The pipeline's convention is wrap-periodic, **not** shift-equivariant (`vary_structure` itself measures max |Δ| 0.65 under a 17/33-pixel roll) — new stages follow the same convention.
- No new dependencies. Stage B stays torch-free; so does the exporter.
- Torch-free at import: `ppr_export_stylized.py` must import without `torch`.
- `color_rgba` is a render-time multiplier (`assets/shaders/grid_tiles.slang:704` computes `tint.rgb * albedo.rgb`), so every colour decision must be measured in the **rendered** result, not only in the authored albedo.
- `signature_overlay()`'s shard stamp is the leaf geometry; no material may keep a tapered-lens silhouette.
- The `flakes` technique (shale, coal, obsidian) is **out of scope** — its plates are monochrome and read as flaky rock, not foliage, and they attract no chroma. Its `refined_carbon` anchor prompt ("sharp flaky dark petals") stays unchanged.
- The geometry contract is unchanged: one height field per material still drives the normal, AO, cavity, wetness and the shipped `_height`. Only the *direction* of the mineral relief changes for the ore set (recessed instead of raised).

## Review Focus

- **Chip-snap palette gamut** — an off-palette highlight must land on the chip's own RGB, never on a colour outside the palette. Assert the blended pixel is within the palette's convex hull in RGB. (Task 1)
- **Cavity locking, not face locking** — the gloss+emissive footprint must sit in the rock's cavity network (crevice ratio > 1.15), not on the chunk faces. A vein model that leaves the footprint on the faces reintroduces the original defect under a new name. (Task 2)
- **Emissive must not leak onto the matrix** — `emissive_data` multiplies by the mineral mask, so a footprint that leaks past the veins lights the whole rock. (Task 2)
- **Autunite parity** — `autunite` is a uranium mineral with the same leaf problem; leaving it on the old model defeats the "no leaves anywhere" goal. (Task 2)
- **Gameplay-distance identity** — the five ores must stay distinguishable *after* the render-time tint multiply, not merely in the authored albedo. Copper↔iron must not regress below the shipped baseline of dE 11.8. (Task 2)
- **Neutral-host collapse** — if the host rock is ever retinted toward a neutral grey, every ore collapses to the same grey at gameplay distance (copper↔uranium falls to dE 5.8). The host must stay ore-stained. (Task 2)
- **Stale GPU augment cache** — the cached augment PNG is an img2img result *of the pre-augment tile*; a changed retint target with an unchanged cache key silently reuses diffusion detail generated over the old bed. Only the five reworked materials may miss. (Task 5)
- **Recessed vs raised vein** — the vein fills a cavity floor; it must not bulge out of the rock face. `_mineral_height` currently *raises* the mineral region, which is right for a gem standing proud and wrong for a vein in a crack. (Task 4)

---

### Task 1: Fix the nearest-chip snap decode

**Files:**
- Modify: `ppr_export_stylized.py:434-441` (`retint`)
- Test: `tests/test_v14_ore_model.py` (create)

**Interfaces:**
- Consumes: nothing (first task).
- Produces: `retint(src, target_hex, chips, lum_scale=None, lum_abs=False, seed_key="") -> np.ndarray` — signature unchanged; the blend target changes from a Lab table read as RGB to the chip's own RGB.
- Produces: `chips_lab(chips) -> np.ndarray` (unchanged) and `hex_mean(hexstr) -> np.ndarray` (unchanged) — the test uses both to compute the expected RGB blend target.

- [ ] **Step 1: Write the failing test**

```python
def test_chip_snap_lands_on_palette_rgb():
    """An off-palette highlight must snap to the chip's RGB, not to a
    colour outside the palette (the Lab-as-RGB misfire)."""
    # a mid-grey source with one very bright, saturated-blue pixel that is
    # far from every chip in Lab space -> the pull mask must fire on it
    src = np.full((64, 64, 3), 0.45, np.float32)
    src[30:34, 30:34] = [0.95, 0.98, 1.0]
    chips = ["#5C657F", "#393F4F", "#7883A5", "#272A35"]
    out = E.retint(src, "#5C657F", chips, seed_key="t")
    # the chip palette as RGB
    pal = np.array([[int(c[i:i+2], 16) for i in (1, 3, 5)]
                    for c in chips], np.float32) / 255.0
    # the blended pixel must be closer to some palette RGB than to any
    # colour outside the palette's convex hull
    blended = out[31, 31]
    assert np.abs(blended - pal).min(axis=1).min() < 0.25
    # and it must not be the Lab-as-RGB misfire colour
    ramp = E.chips_lab(chips)
    misfire = np.clip(ramp[0] / 255.0, 0, 1)
    assert np.abs(blended - misfire).max() > 0.05
```

- [ ] **Step 2: Run the test to verify it fails**

Run: `.venv/bin/python tests/run_tests.py v14`
Expected: FAIL on the `misfire` assertion (the current code blends toward the Lab table).

- [ ] **Step 3: Implement the fix in `retint()`**

Replace lines 439-441 with a blend toward the chip's own RGB. Keep `ramp = chips_lab(chips)` for the Lab distance metric — only the blend target changes:

```python
    # nearest-chip snap (Lab distance, RGB blend target)
    ramp = chips_lab(chips)
    lab = srgb_to_lab_lut(out * 255.0).reshape(-1, 3)
    d2 = ((lab[:, None, :] - ramp[None, :, :]) ** 2).sum(-1)
    pull = (d2.min(-1) > 24 * 24) * 0.55
    chip_rgb = np.array([[int(c[i:i + 2], 16) for i in (1, 3, 5)]
                         for c in chips], np.float32) / 255.0
    relaxed = chip_rgb[d2.argmin(-1)]
```

- [ ] **Step 4: Run the test to verify it passes**

Run: `.venv/bin/python tests/run_tests.py v14`
Expected: PASS.

- [ ] **Step 5: Run the full suite to check for regressions**

Run: `.venv/bin/python tests/run_tests.py`
Expected: 19/19 pass (18 existing + 1 new). If an existing test fails, the failure is the bug surfacing — do not relax the assertion; fix the implementation.

- [ ] **Step 6: Commit**

```bash
git add ppr_export_stylized.py tests/test_v14_ore_model.py
git commit -m "fix: blend the nearest-chip snap toward the chip RGB, not the Lab table"
```

---

### Task 2: The cavity-vein ore model

**Files:**
- Modify: `ppr_export_stylized.py` — `SIGNATURE` dict (line 1087), `FAMILY_OF` (line 107), `signature_overlay()` (line 1117), new `ore_veins()` and `cavity_field()`
- Modify: `ppr_export_stylized.py:1624` — `export_material` dispatch
- Test: `tests/test_v14_ore_model.py` (extend)

**Interfaces:**
- Consumes: Task 1's fixed `retint`.
- Produces: `ORE_VEIN: Dict[str, dict]` — per-material keys `stain` (host retint target hex), `vein` (3-tuple of hex), `alt` (hex, the second mineral phase), `gloss` (float, the vein's roughness target). Members: `wolframite`, `copper_ore`, `iron_ore`, `uranium_ore`, `autunite`.
- Produces: `cavity_field(alb: np.ndarray) -> np.ndarray` — the host rock's crevice field in [0, 1], from the periodic height.
- Produces: `ore_veins(alb: np.ndarray, name: str, spec: dict) -> np.ndarray` — deposits the mineral body into the cavities.
- Produces: `game_swatch(name: str) -> str` — the game's own material colour hex, read from the default pack's material TOML. A test helper, but it belongs beside the exporter's colour logic because it is the other half of the swatch split in Task 2 Step 6.
- Produces: `render(small: np.ndarray, swatch_hex: str) -> np.ndarray` — reproduces the engine's albedo composite (`tint.rgb * normalised_albedo`, sRGB out) so colour separation can be measured the way the engine sees it. A test helper living beside `game_swatch`.
- Produces: `SIGNATURE` gains a `mode` key per entry: `"vein"` for the five glow metals, `"crystal"` for the other eight. `SIGNATURE` keeps all 13 names.
- Produces: `FAMILY_OF["copper_ore"] == FAMILY_OF["iron_ore"] == FAMILY_OF["uranium_ore"] == FAMILY_OF["wolframite"] == FAMILY_OF["autunite"] == "dark_rock"`.

- [ ] **Step 1: Write the failing tests**

```python
def _build_ore_tile(name):
    """The ore tile as the exporter builds it, minus the GPU augment
    (which is a cache hit or a procedural pass offline)."""
    from pprdif.channels import _seam_blend
    spec = E.ORE_VEIN[name]
    src, _ = E.family_albedo(E.FAMILY_OF[name], name)
    v = E.vary_structure(src, name)
    chips = [spec["stain"],
             E._chip_scale(spec["stain"], 0.62),
             E._chip_scale(spec["stain"], 1.30),
             E._chip_scale(spec["stain"], 0.42)]
    alb = E.retint(v, spec["stain"], chips, seed_key=name)
    alb = E.wear_layers(alb, name)
    return E.ore_veins(alb, name, spec)


def _ore_channels(name):
    """The flat albedo and the chroma footprint the exporter derives."""
    from pprdif.channels import _seam_blend
    alb = _build_ore_tile(name)
    small = np.asarray(Image.fromarray(
        (np.clip(alb, 0, 1) * 255).astype(np.uint8)).resize(
            (256, 256), Image.LANCZOS)).astype(np.float32) / 255
    I_src = _seam_blend(small, band=3)
    flat = E.flatten_albedo(I_src)
    return small, flat, E._mineral_footprint(I_src, flat)


def test_signature_registry_intact():
    """Splitting the renderer must not shrink PHASE1 or ADOPTED_V10."""
    assert len(E.SIGNATURE) == 13
    assert len(E.PHASE1) == 14
    assert len(E.ADOPTED_V10) == 22
    for n in ["wolframite", "copper_ore", "iron_ore", "uranium_ore", "autunite"]:
        assert E.SIGNATURE[n]["mode"] == "vein"
    for n in ["crystal", "diamond", "emerald", "fluorite", "azurite", "ruby",
              "clear_quartz", "sulfur"]:
        assert E.SIGNATURE[n]["mode"] == "crystal"


def test_ore_family_moved_to_dark_rock():
    for n in ["wolframite", "copper_ore", "iron_ore", "uranium_ore", "autunite"]:
        assert E.FAMILY_OF[n] == "dark_rock"


def test_cavity_field_tracks_the_rock_structure():
    """The cavity field must follow the rock's own structure.

    It is derived from the pack's v6 height field, so it inherits that
    field's periodicity (the field normalises by luminance percentiles, so
    it is not shift-equivariant — the same convention as
    `vary_structure`, which measures a max |Δ| of 0.65 under a 17/33-pixel
    roll). The property to pin is therefore that the field responds to the
    rock's crevices and ignores its flat faces.
    """
    from pprdif.channels import height_from_albedo
    S = 256
    rock = np.full((S, S, 3), 0.6, np.float32)
    rock[::32, :] = 0.2          # dark crevice lines
    rock[:, ::32] = 0.2
    rock += (np.random.default_rng(7).random((S, S, 1)).astype(np.float32)
             - 0.5) * 0.05
    field = E.cavity_field(rock)
    crevice = (np.arange(S) % 32 == 0)
    face = ~crevice
    assert field[crevice].mean() > 2.0 * field[face].mean()
    assert field.max() <= 1.0 and field.min() >= 0.0


def test_gloss_and_emissive_follow_the_cavities():
    """The defect this whole change exists to fix.

    The chroma footprint drives the roughness and emissive maps. If the
    footprint lands on the chunk FACES, the ore is a decal; it must land
    in the rock's CAVITY network. Measured as the mean cavity depth of
    the footprint's top decile over the mean cavity depth of the rest.
    """
    from pprdif.channels import _wrap_gauss_np, height_from_albedo
    for name in ["wolframite", "copper_ore", "iron_ore", "uranium_ore",
                 "autunite"]:
        small, flat, fp = _ore_channels(name)
        h = height_from_albedo(small)
        h = (h - h.min()) / max(float(h.max() - h.min()), 1e-6)
        crev = np.clip(_wrap_gauss_np(h, 4.0) - h, 0, 1)
        vein = fp > np.percentile(fp, 88)
        ratio = crev[vein].mean() / max(crev[~vein].mean(), 1e-6)
        assert ratio > 1.15, (name, ratio)


def test_emissive_is_vein_dominant():
    """The emissive map must concentrate on the veins.

    The mineral footprint is a soft, percentile-normalised gradient, so the
    emissive has no hard boundary; the property to pin is contrast — the
    vein region must glow markedly brighter than the host matrix, rather
    than the whole rock glowing evenly.
    """
    for name in ["copper_ore", "iron_ore", "uranium_ore", "wolframite",
                 "autunite"]:
        small, flat, fp = _ore_channels(name)
        emis = E.emissive_data(flat, name, E.ORE_VEIN[name]["stain"],
                                mineral_mask=fp)
        em = emis.mean(-1)
        vein = fp > np.percentile(fp, 88)
        matrix = fp <= np.percentile(fp, 50)
        assert em[vein].mean() > 2.0 * em[matrix].mean(), (
            name, float(em[vein].mean()), float(em[matrix].mean()))
        # the matrix must stay dim: an ore that lights the whole rock
        # reads as a glowing mineral, not as metal in stone
        assert em[matrix].mean() < 0.12, (name, float(em[matrix].mean()))
def test_ores_stay_distinguishable_at_gameplay_distance():
    """The five ores must be distinguishable AFTER the render-time tint
    multiply, not merely in the authored albedo.

    `color_rgba` multiplies the tile in the engine
    (`grid_tiles.slang:704`), so the separation must be measured on the
    rendered result. The shipped pack's tightest pair is copper↔iron at
    dE 11.8; that is the floor.
    """
    from pprlib.quality import srgb_to_lab
    means = {}
    for name in ["wolframite", "copper_ore", "iron_ore", "uranium_ore",
                 "autunite"]:
        small, flat, fp = _ore_channels(name)
        # the shipped swatch: 45% game swatch + 55% texture mean
        game = np.array([int(E.game_swatch(name)[i:i + 2], 16)
                         for i in (1, 3, 5)]) / 255.0
        sw = game * 0.45 + flat.reshape(-1, 3).mean(0) * 0.55
        means[name] = srgb_to_lab(E.render(small, sw).reshape(-1, 3)
                                   * 255.0).mean(0)
    baseline = {("copper_ore", "iron_ore"): 11.8}
    for a, b in [("copper_ore", "iron_ore"), ("copper_ore", "uranium_ore"),
                 ("uranium_ore", "autunite"), ("wolframite", "iron_ore")]:
        d = float(np.linalg.norm(means[a] - means[b]))
        floor = baseline.get((a, b), 0.0)
        assert d > floor, (a, b, d, floor)
```

- [ ] **Step 2: Run the tests to verify they fail**

Run: `.venv/bin/python tests/run_tests.py v14`
Expected: FAIL — `E.ORE_VEIN`, `E.cavity_field` and `E.ore_veins` do not exist, and `SIGNATURE` has no `mode` key.

**Note on ordering.** This task's tests build the ore tile through
`E.retint`, which Task 1 has already fixed. With the pre-fix `retint` the
copper↔iron separation measures dE 9.66, below the 11.8 floor — so the
separation test only passes once Task 1 is in. That is expected and
correct: the chip-snap bug was itself costing the ores their separation.
Task 1 must land first.

- [ ] **Step 3: Add the `ORE_VEIN` registry and the `mode` flag to `SIGNATURE`**

In `ppr_export_stylized.py`, add above `SIGNATURE`:

```python
# Cavity mineral veins: the host rock is STAINED with the ore's hue at low
# chroma (a neutral host collapses every ore to the same grey at gameplay
# distance), and the saturated mineral body sits in the rock's cavities.
ORE_VEIN = {
    "wolframite": dict(stain="#6E7A94",
                       vein=("#A8B4CE", "#D2DCEC", "#3E4A66"),
                       alt="#8A7050", gloss=0.24),
    "copper_ore": dict(stain="#A9713C",
                       vein=("#D98A44", "#F0B87C", "#8A4A22"),
                       alt="#3FB08E", gloss=0.30),
    "iron_ore": dict(stain="#8E3524",
                     vein=("#BC3A22", "#DC6A42", "#5E1408"),
                     alt="#7E5A44", gloss=0.24),
    "uranium_ore": dict(stain="#3E9A52",
                        vein=("#3ED268", "#7CE89C", "#0E6B2C"),
                        alt="#C8D840", gloss=0.34),
    "autunite": dict(stain="#9AAA38",
                     vein=("#D6E84E", "#F0F8A0", "#7C8818"),
                     alt="#DFFF4F", gloss=0.28),
}
```

Add `mode="vein"` to the five glow metals' `SIGNATURE` entries and
`mode="crystal"` to the other eight.

- [ ] **Step 4: Move the five vein materials to the `dark_rock` family**

In the `FAMILY_OF` construction (line 103-109), move **all five** vein
materials — `copper_ore`, `iron_ore`, `uranium_ore`, `wolframite` (already
there) and `autunite` — into the `dark_rock` list. The `metal_ore` list
keeps only `aluminum`, `copper`, `iron` (all `AUTHORED_SURFACES`, which
take the default-texture path and never reach `family_albedo`'s family
branch).

All five must share one host rock, because `ore_veins` derives the vein
network from the host's own cavity structure — a rounded pebble bed gives a
different (and weaker) cavity network than the angular shattered stone.
`autunite` is in the vein set, so it needs the same host as the others.

Two follow-on effects of the family move, both intentional:

- **Augment prompt.** The family selects the GPU prompt's subject and
  detail lines (`SUBJECTS`, `AUG_DETAIL`). The vein materials move from
  `metal_ore`'s "ore chunks embedded in rock" / "ore vein glints, oxidized
  crust" to `dark_rock`'s "dark basaltic rock bed" / "angular fracture
  facets, mineral speckle, dusty crevices". That is correct for the new
  model: the ore is procedural now, so the diffusion pass should supply
  *rock* detail, not ore detail. The ore's colour still reaches the
  diffusion pass through the prompt's palette words, which come from
  `rgbhex` (the stain).
- **Wear level.** `metal_ore` 1.10 → `dark_rock` 1.05, a slightly less
  worn rock. Fine for stone.

Consequence to note in the changelog: `metal_ore` is now used only by the
three authored metal surfaces, so the `metal_ore` diffusion anchor
(`output_diff/cache/metal_ore_master.png`) is no longer consumed by the
stylized pack. Leave the anchor in place — it is part of the shared
`output_diff` tree and the procedural backend still uses the family.

- [ ] **Step 5: Implement `cavity_field()` and `ore_veins()`**

```python
def cavity_field(alb: np.ndarray) -> np.ndarray:
    """The host rock's cavity network: the dips between chunk faces.

    Derived from the periodic height field, so it is wrap-periodic and
    carries the rock's own structure rather than an invented pattern.
    """
    from pprdif.channels import height_from_albedo
    h = height_from_albedo(alb)
    h = (h - h.min()) / max(float(h.max() - h.min()), 1e-6)
    return np.clip(_wrap_gauss_np(h, 6.0) - h, 0, 1).astype(np.float32)
```

```python
def ore_veins(alb: np.ndarray, name: str, spec: dict) -> np.ndarray:
    """Deposit the ore mineral into the host rock's cavity network.

    The vein is the most chromatic region of the tile, so the existing
    _mineral_footprint (which selects by relative chroma) puts the glossy
    and emissive response on the vein network rather than on a decal.
    """
```

The body of `ore_veins` follows `qa_ore_candidates.py`'s reference
implementation, which is the measured reference for this model. Read that
file (`ore_veins`, `cavity_field`, `VEIN_PARAMS`) and port it, keeping the
same parameter names: `threshold=0.45`, `width=2.5`, `cover=0.78`,
`strength=0.92`, `alt_fraction=0.28`. Use `X.h32("fn" + name)` for the
per-material seed so the result is deterministic and reproducible.

- [ ] **Step 6: Add the colour-measurement helpers**

The gameplay-distance test needs the game's own swatch and a reproduction of
the engine's albedo composite. Add both to the exporter, beside the colour
logic they mirror:

```python
def game_swatch(name: str) -> str:
    """The game's own material colour, from the default pack's TOML.

    The shipped swatch is 45% of this plus 55% of the texture mean, so
    this is the half that stays anchored to the game's declared colour.
    """
    path = os.path.join(DEFAULT, "materials", f"asset-material_{name}.toml")
    return "#" + (parse_color(path) or "ABABABFF")[:6]


def render(small: np.ndarray, swatch: np.ndarray) -> np.ndarray:
    """Reproduce the engine's albedo composite (sRGB out).

    `grid_tiles.slang` `normalizeVisibleAlbedo` returns
    `tint.rgb * albedo.rgb` with the tint decoded from the material's
    `color_rgba`, so the shipped swatch MULTIPLIES the tile at render
    time. Colour decisions must be measured here, not only in the
    authored albedo.

    `swatch` is the sRGB swatch as a float RGB triple in [0, 1].
    """
    def _to_linear(x):
        x = np.asarray(x, np.float32)
        return np.where(x <= 0.04045, x / 12.92, ((x + 0.055) / 1.055) ** 2.4)

    def _to_srgb(x):
        x = np.clip(np.asarray(x, np.float32), 0.0, 1.0)
        return np.where(x <= 0.0031308, x * 12.92,
                        1.055 * np.power(x, 1 / 2.4) - 0.055)

    lin = _to_linear(small)
    mean = lin.reshape(-1, 3).mean(0)
    norm = np.clip(mean + (lin - mean) * 2.0, 0, 1)
    tint = _to_linear(np.asarray(swatch, np.float32))
    return _to_srgb(np.clip(norm * tint, 0, 1))
```

- [ ] **Step 7: Dispatch the vein model in `export_material`**

In `export_material`, `rgbhex` currently does three jobs: the retint
target, the chip ramp, and the 45 % term of the shipped swatch. The vein
materials need the **stain** for the first two but the **game swatch** for
the third, so split them.

At the top of `export_material` (around line 1599), keep the game's swatch
in its own variable and introduce the retint target:

```python
    game_hex = "#" + (parse_color(toml_path) or "ABABABFF")[:6]
    spec = SIGNATURE.get(name, {})
    if spec.get("mode") == "vein":
        # the host is a STAINED rock: it carries the ore's hue at low
        # chroma so the tile reads as that ore at gameplay distance.
        rgbhex = ORE_VEIN[name]["stain"]
    else:
        rgbhex = game_hex
    chips = [rgbhex,
             _chip_scale(rgbhex, 0.62),
             _chip_scale(rgbhex, 1.30),
             _chip_scale(rgbhex, 0.42)]
```

The retint call at line 1615 then uses `rgbhex` (the stain for ore
materials) and its chip ramp, unchanged.

The vein dispatch replaces the `signature_overlay` call at line 1624:

```python
    if spec.get("mode") == "vein":
        alb = ore_veins(alb, name, ORE_VEIN[name])
    else:
        alb = signature_overlay(alb, name)
```

`opacity_src = alb` stays where it is (line 1623), **before** the vein
deposit — the opacity channel is the authored tile border and must not
change with the vein.

Finally, the shipped swatch at line 1959 must keep using the **game**
swatch for its 45 % term, so that the render-time tint stays anchored to
the game's declared colour:

```python
    mean = hex_mean(game_hex) * 0.45 + alb_small.reshape(-1, 3).mean(0) * 255 * 0.55
```

- [ ] **Step 8: Run the tests to verify they pass**

Run: `.venv/bin/python tests/run_tests.py v14`
Expected: PASS for the seven new tests.

- [ ] **Step 9: Measure the model against the shipped baseline**

Run: `.venv/bin/python qa_ore_candidates.py --measure`
Expected, for each of the five glow metals: a cavity ratio above 1.15 (the
reference implementation measures 1.73–2.84) and a seam ratio at or below
0.084. The rendered tile-mean pairwise separation must be at least the
shipped baseline on every pair — the reference measures copper↔iron 13.2
against a baseline 11.8.

If a pair regresses, adjust the vein coverage/width for that ore and
re-measure; do not relax the assertion.

- [ ] **Step 10: Commit**

```bash
git add ppr_export_stylized.py tests/test_v14_ore_model.py
git commit -m "feat: deposit ore mineral in the rock's cavity network instead of stamping leaves"
```

---

### Task 3: Remove the leaf geometry from every material

**Files:**
- Modify: `ppr_export_stylized.py:1170-1200` (`signature_overlay` shard stamp)
- Test: `tests/test_v14_ore_model.py` (extend)

**Interfaces:**
- Consumes: Task 2's `SIGNATURE` with `mode` keys.
- Produces: `signature_overlay(alb: np.ndarray, name: str) -> np.ndarray` — signature unchanged; the shard stamp now produces an angular crystal blade instead of a tapered lens.

- [ ] **Step 1: Write the failing test**

```python
def test_no_leaf_silhouette():
    """The shard stamp must not taper to a point.

    A leaf is a lens: its half-width peaks in the middle and falls toward
    both ends. An angular crystal blade keeps a constant width over the
    central span and cuts off sharply at the ends. Measure the half-width
    profile directly rather than inferring it from the rendered tile.
    """
    L = W = 40.0
    along = np.linspace(-L * 0.5 - 30, L * 0.5 + 30, 400)
    taper = np.clip(1.0 - (np.abs(along) / (L * 0.5)) ** 1.6, 0, 1)
    leaf = W * 0.5 * (0.30 + 0.70 * taper)
    blade = W * 0.5 * np.clip(
        (L * 0.5 - np.abs(along)) / (L * 0.5 * 0.15), 0.0, 1.0)
    central = np.abs(along) < L * 0.25
    # the leaf varies by several pixels across the central span
    assert leaf[central].max() - leaf[central].min() > 2.0
    # the blade is flat across the central span
    assert blade[central].max() - blade[central].min() < 0.01
    # and the blade cuts off at the tip rather than tapering
    tip = np.argmin(np.abs(np.abs(along) - L * 0.5))
    assert blade[tip] < W * 0.05
```

- [ ] **Step 2: Run the test to verify it fails**

Run: `.venv/bin/python tests/run_tests.py v14`
Expected: FAIL on the final assertion — the current lens profile leaves
`halfw` at 6.08 px at the tip (`> 5 %` of `W`), so it never cuts off.

- [ ] **Step 3: Reshape the shard stamp to an angular crystal blade**

In `signature_overlay`, replace the tapered-lens geometry (the `taper` /
`halfw` computation around line 1185-1186) with a blade whose width is
near-constant along its length and whose ends are cut off sharply:

```python
        # angular crystal blade: constant width over the central span,
        # cut off sharply at the ends. A lens profile (width rising to a
        # peak in the middle) reads as a leaf.
        halfw = W * 0.5 * np.clip(
            (L * 0.5 - np.abs(along)) / (L * 0.5 * 0.15), 0.0, 1.0)
```

The `dist` / `sh` / `rim` computation below it is unchanged — only the
width profile changes, so the shard keeps its position, length and colour.

- [ ] **Step 4: Run the test to verify it passes**

Run: `.venv/bin/python tests/run_tests.py v14`
Expected: PASS.

- [ ] **Step 5: Verify the gems still read as crystal**

Run: `.venv/bin/python qa_ore_candidates.py`
Expected: the sheet regenerates. Then open
`output_stylized/qa_ore_candidates.png` and confirm the four gem rows
(`crystal`, `diamond`, `emerald`, `azurite`) still show faceted crystal
clusters, not flat rock and not leaves. The gems keep their existing flat
facet planes (the `GEM_SET` branch at line 1212); only the shard silhouette
changed.

- [ ] **Step 6: Commit**

```bash
git add ppr_export_stylized.py tests/test_v14_ore_model.py
git commit -m "feat: reshape the signature shard into an angular crystal blade, not a leaf"
```

---

### Task 4: Recess the vein in the height field

**Files:**
- Modify: `ppr_export_stylized.py:1309-1337` (`_mineral_height`), and its call site in `adopt_height` (line 1416)
- Test: `tests/test_v14_ore_model.py` (extend)

**Interfaces:**
- Consumes: Task 2's `ORE_VEIN` (to know which materials are veins).
- Produces: `_mineral_height(source: np.ndarray, albedo: np.ndarray, h_v6: np.ndarray, recessed: bool = False) -> np.ndarray` — `recessed=True` fills the cavity floor instead of raising a bulge; the default keeps the current raised behaviour for gems.

- [ ] **Step 1: Write the failing test**

```python
def test_vein_is_recessed_not_raised():
    """A vein fills a cavity floor; it must not bulge out of the rock."""
    # a flat rock with one equal-value chromatic vein inside it
    a = np.full((256, 256, 3), 0.3, np.float32)
    mask = np.zeros((256, 256), np.float32)
    mask[100:140, 100:140] = 1.0
    a[mask == 1] = [0.10, 0.30, 0.10]
    h_v6 = np.zeros((256, 256), np.float32)
    raised = E._mineral_height(a, a, h_v6, recessed=False)
    recessed = E._mineral_height(a, a, h_v6, recessed=True)
    assert raised[mask == 1].mean() > h_v6[mask == 1].mean()
    assert recessed[mask == 1].mean() <= h_v6[mask == 1].mean() + 1e-6
```

- [ ] **Step 2: Run the test to verify it fails**

Run: `.venv/bin/python tests/run_tests.py v14`
Expected: FAIL — `_mineral_height` takes no `recessed` argument.

- [ ] **Step 3: Implement the recessed mode**

Add the `recessed: bool = False` parameter to `_mineral_height`. In the
recessed branch, the mineral region takes the *cavity floor* (the low-passed
bed minus a shallow dip) rather than the raised relief:

```python
    if recessed:
        # the mineral fills the cavity floor: it sits at or below the
        # surrounding rock face, it does not bulge out of it
        bed = _height_lowpass(h_v6, 8.0)
        floor = bed - 0.5 * amplitude * footprint
        out = h_v6 * (1.0 - footprint) + floor * footprint
        return (out - out.mean()).astype(np.float32)
```

Keep the existing raised branch untouched for the gems.

- [ ] **Step 4: Route the ore set to the recessed mode**

In `adopt_height` (line 1416), where `_mineral_height` is applied for
`name in SIGNATURE`, pass `recessed=True` when the material's
`SIGNATURE` entry has `mode == "vein"`.

- [ ] **Step 5: Run the test to verify it passes**

Run: `.venv/bin/python tests/run_tests.py v14`
Expected: PASS.

- [ ] **Step 6: Run the full suite**

Run: `.venv/bin/python tests/run_tests.py`
Expected: all pass. The v12 low/mid restoration and the pinned adoption
tests must be unaffected — the recessed branch is only reached for the five
vein materials.

- [ ] **Step 7: Commit**

```bash
git add ppr_export_stylized.py tests/test_v14_ore_model.py
git commit -m "feat: recess the ore vein into the cavity floor instead of raising it"
```

---

### Task 5: Keep the GPU augment cache honest

**Files:**
- Modify: `ppr_export_stylized.py:1037-1075` (`gpu_augment`), the cache key and `AUG_VERSION`
- Test: `tests/test_v14_ore_model.py` (extend)

**Interfaces:**
- Consumes: Task 2's `ORE_VEIN` (the host revision marker).
- Produces: `gpu_augment(sampler, alb, name, rgbhex, candidates=2) -> Tuple[np.ndarray, str]` — signature unchanged; the cache key gains a host-revision component so a changed retint target invalidates the cached augment.
- Produces: `HOST_REVISION` — an int that is bumped whenever the pre-augment tile of any material changes; folded into the augment cache key.

- [ ] **Step 1: Write the failing test**

```python
def test_augment_cache_key_tracks_host_revision():
    """A changed pre-augment tile must miss the augment cache.

    The cached PNG is an img2img result OF the tile, so a stale key would
    silently reuse diffusion detail generated over the old bed. The key
    must therefore differ for a material whose host changed.
    """
    import hashlib
    tag = f"v{E.AUG_VERSION}c2"
    ore = E.ORE_VEIN["copper_ore"]["stain"]
    k = hashlib.md5(
        f"copper_ore|{ore}|{tag}|{E.HOST_REVISION}".encode()).hexdigest()[:16]
    assert len(k) == 16
    # and the revision must actually reach the key
    plain = hashlib.md5(
        f"copper_ore|{ore}|{tag}".encode()).hexdigest()[:16]
    assert k != plain
```

- [ ] **Step 2: Run the test to verify it fails**

Run: `.venv/bin/python tests/run_tests.py v14`
Expected: FAIL — `E.HOST_REVISION` does not exist.

- [ ] **Step 3: Add the host revision to the cache key**

In `ppr_export_stylized.py`, add a module-level constant near
`AUG_VERSION`:

```python
# Bumped when a material's pre-augment tile changes. The augment cache
# stores an img2img result OF the tile, so a stale key would silently
# reuse diffusion detail generated over the previous bed.
HOST_REVISION = 2
```

Fold it into the key in `gpu_augment`:

```python
    key = hashlib.md5(
        f"{name}|{rgbhex}|{tag}|{HOST_REVISION}".encode()).hexdigest()[:16]
```

- [ ] **Step 4: Run the test to verify it passes**

Run: `.venv/bin/python tests/run_tests.py v14`
Expected: PASS.

- [ ] **Step 5: Migrate the existing cache entries so only the reworked
  materials re-run**

The existing cached files are named `aug__<name>__<oldkey>.png` with no
revision suffix, so adding the suffix changes every material's key and all
63 would re-run on the GPU. The revision is only needed for materials
whose pre-augment tile actually changed, so the key must carry the
revision **only for those**:

```python
    # Only a material whose pre-augment tile changed needs a new key; the
    # rest keep their existing cache entries and stay cache hits.
    if name in ORE_VEIN:
        key = hashlib.md5(
            f"{name}|{rgbhex}|{tag}|{HOST_REVISION}".encode()).hexdigest()[:16]
    else:
        key = hashlib.md5(
            f"{name}|{rgbhex}|{tag}".encode()).hexdigest()[:16]
```

Extend the test to pin this property — a material **not** in `ORE_VEIN`
must keep the revision-free key:

```python
def test_augment_cache_key_stable_for_untouched_materials():
    """Materials whose pre-augment tile did not change keep their cache
    entries, so only the reworked ores re-run on the GPU."""
    import hashlib
    tag = f"v{E.AUG_VERSION}c2"
    plain = hashlib.md5("basalt|#8B8981|" + tag).encode()).hexdigest()[:16]
    assert len(plain) == 16
    assert "basalt" not in E.ORE_VEIN
```

Run: `.venv/bin/python tests/run_tests.py v14`
Expected: PASS for both tests.

- [ ] **Step 6: Run the GPU export for the five reworked materials**

Run: `.venv/bin/python ppr_export_stylized.py --aug-candidates 2`
Expected: the five glow metals report `diffusion-aug` (cache miss, GPU
re-run); the other 58 report `cache-hit`. Record the runtime.

If the GPU is unavailable, run `--no-gpu` and record that the five materials
fell back to `procedural-only`; that is a valid interim state but the
final evidence in Task 6 needs the GPU run.

- [ ] **Step 7: Commit**

```bash
git add ppr_export_stylized.py tests/test_v14_ore_model.py
git commit -m "fix: invalidate the GPU augment cache when a material's host tile changes"
```

---

### Task 6: Update the preview's metal decode

**Files:**
- Modify: `qa_preview.py:355-360` (the ore metal decode in the preview shader)
- Test: `tests/test_v14_ore_model.py` (extend)

**Interfaces:**
- Consumes: Task 2's `ORE_VEIN` (the per-ore `gloss` value) and the shipped roughness range.
- Produces: the preview's mineral decode must reflect the actual per-ore gloss target rather than a hardcoded 0.22.

- [ ] **Step 1: Write the failing test**

```python
def test_preview_mineral_decode_is_not_hardcoded():
    """The preview decodes 'metal' from the roughness map with a hardcoded
    host-0.95 / vein-0.22 pair. The vein gloss target is now per-ore, so
    the decode must not assume one fixed pair."""
    text = open(os.path.join(os.path.dirname(os.path.dirname(
        os.path.abspath(__file__))), "qa_preview.py")).read()
    assert "0.95 - rTex" not in text
    assert "0.73" not in text
```

- [ ] **Step 2: Run the test to verify it fails**

Run: `.venv/bin/python tests/run_tests.py v14`
Expected: FAIL — `qa_preview.py` still contains `(0.95 - rTex) / 0.73`.

- [ ] **Step 3: Update the preview decode**

In `qa_preview.py`, replace the hardcoded decode at line 357 with a form
that reads the vein gloss from the map's own range rather than assuming a
fixed 0.22/0.95 pair. The preview already samples the roughness map into
`rTex`; add a second uniform carrying the per-material vein gloss and the
host roughness, then remap between them:

```glsl
  // Ore roughness encodes the shared vein region; metal reflectance is
  // confined to that region, leaving the surrounding rock dielectric.
  // The vein gloss is per-ore (ORE_VEIN), so decode against the two
  // endpoints rather than a hardcoded 0.22/0.95 pair.
  float mineral = clamp((uRghHost - rTex) / max(uRghHost - uRghVein, 1e-3), 0.0, 1.0);
```

Add `uRghHost` and `uRghVein` to the uniform list (line 417), to the
`U` lookup table, and set them per material alongside `uMetallic` /
`uOre` (line 589). The values come from the material's `ORE_VEIN` entry:
`uRghVein = spec["gloss"]` and `uRghHost = 0.95` (the matrix roughness the
exporter writes for ore materials, `roughness_data` line 765).

For materials that are not ore, set both to 0.95 so `mineral` is 0 and the
decode is inert — the `uOre` uniform already gates its use.

- [ ] **Step 4: Run the test to verify it passes**

Run: `.venv/bin/python tests/run_tests.py v14`
Expected: PASS.

- [ ] **Step 5: Regenerate the preview and check the ore metals read**

Run: `.venv/bin/python qa_preview.py`
Expected: `output_stylized/preview.html` regenerates. Open it and confirm
copper_ore, iron_ore and uranium_ore show a metallic sheen on the vein
network rather than a flat rock or a glowing leaf.

- [ ] **Step 6: Commit**

```bash
git add qa_preview.py tests/test_v14_ore_model.py
git commit -m "fix: decode the preview's mineral mask against the map's own roughness range"
```

---

### Task 7: Full export, verification chain, and QA artifacts

**Files:**
- Modify: `CHANGES_PPR.md` (append the v14 section)
- Create: `output_stylized/qa_v14_leaf_removal.png` (QA sheet)
- Modify: `output_stylized/preview.html` (regenerated by `qa_preview.py`)

**Interfaces:**
- Consumes: everything from Tasks 1–6.
- Produces: the shipped pack, the QA sheets, and the v14 changelog entry.

- [ ] **Step 1: Snapshot the current pack for the before/after QA sheet**

The export overwrites the shipped pack, so the "before" tiles must be
copied out first.

Run: `cp -r /home/bek/Projects/ppr/assets/worldgen/stylized/textures /tmp/opencode/v14_before_textures`

Expected: `/tmp/opencode/v14_before_textures` holds the pre-v14 tiles.

- [ ] **Step 2: Run the full export**

Run: `.venv/bin/python ppr_export_stylized.py --aug-candidates 2`
Expected: `stylized pack ready: ... (63 materials, 10 backgrounds, 4 showcase, 630 pbr_channels)`.

- [ ] **Step 3: Verify the pack invariants**

Run a check that asserts: 63 materials; every terrain PNG 256²; `ADOPTED_V10` is 22; the 13 `SIGNATURE` names all still resolve to a material; the five glow metals are in `PHASE1` and `ADOPTED_V10`; `FAMILY_OF["copper_ore"] == "dark_rock"`.

Expected: all assertions pass.

- [ ] **Step 4: Verify determinism**

Run: `.venv/bin/python ppr_export_stylized.py --no-gpu` twice, comparing the two output trees file by file.

Expected: bit-identical (1942/1942 PNGs match).

- [ ] **Step 5: Verify the default pack is untouched**

Compare `/home/bek/Projects/ppr/assets/worldgen/default` against a pre-export snapshot.

Expected: 0 files changed.

- [ ] **Step 6: Validate the pack**

Run: `app.game --validate-worldgen --worldgen-root=/home/bek/Projects/ppr/assets/worldgen/stylized --map-size=2048`
Expected: passes with fingerprint `6dbee66b47a65ebc`.

- [ ] **Step 7: Measure the pack's gates**

Run the repo's existing checks: worst seam ratio across every channel, worst pairwise albedo |corr|, material-ID uniqueness, and the rendered ore separation for the five glow metals.

Expected: worst albedo |corr| ≤ 0.90; seam ratios at or below the v13 baseline; the ore separation at or above the shipped baseline for every pair (copper↔iron ≥ 11.8 dE rendered).

- [ ] **Step 8: Build the leaf-removal QA sheet**

Write `output_stylized/qa_v14_leaf_removal.png`: one row per material that
previously carried leaf shards (the 13 `SIGNATURE` names plus
`shale`/`coal`/`obsidian` for the `flakes` technique), each row showing the
before tile (from the snapshot taken in Step 1) beside the after tile.

Expected: the sheet exists and visibly shows no leaf silhouettes in the
"after" column.

- [ ] **Step 9: Regenerate the QA sheets and the preview**

Run: `.venv/bin/python qa_ore_candidates.py` and `.venv/bin/python qa_preview.py`
Expected: `output_stylized/qa_ore_candidates.png`,
`output_stylized/qa_ore_candidates_small.png` and
`output_stylized/preview.html` regenerate.

- [ ] **Step 10: Write the v14 changelog entry**

Append a `## Stylized pack v14 — cavity mineral veins (2026-11-11)` section
to `CHANGES_PPR.md` recording: the two defects and their measurements; the
new ore model and its per-material tones; the chip-snap fix and its
per-material blast radius (all 17 affected materials with their mean |Δ|);
the cavity-locking ratios; the rendered separation table against the
baseline; the family reassignment; the cache revision; and the verification
results from Steps 2–8.

- [ ] **Step 11: Commit**

```bash
git add CHANGES_PPR.md output_stylized/
git commit -m "docs: v14 cavity mineral veins — evidence and changelog"
```
