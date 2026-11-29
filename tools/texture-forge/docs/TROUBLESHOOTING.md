# Troubleshooting & known traps

> Historical provider documentation. For current authoring, see [Texture Forge](../README.md).

This file records the failures that actually happened in this pipeline, with
the mechanism and the fix. Read it before re-deriving a fix.

---

## 1. A wrap seam appears (G1)

Symptoms: `validation_report.json → details.G1.<material>/<channel>` ratio
jumps above 1.02 while the rest of the channels are fine.

Causes seen in this repo:

1. **Non-periodic screen-space gradient.** The current `cavern/albedo` ratio
   of **31.003** comes from this line in `_render_cavern`:
   ```python
   col = col * (0.42 + 0.58 * smoothstep(0.10, 0.95, yn))[..., None]
   ```
   `yn` runs 0→1 down the image, so the first and last rows differ by the whole
   gradient. Any term that is a function of absolute `y` or `x` breaks the
   wrap, no matter how subtle.
   **Fix:** use a periodic function of the normalized coordinate (e.g.
   `0.5 + 0.5*sin(2π·yn + phase)`), a wrapped fbm, or a constant. If the look
   needs a vertical falloff, bake it into the material's broad fbm instead.

2. **OpenCV blur without wrap.** OpenCV 5 rejects `borderType=cv2.BORDER_WRAP`
   for Sobel/Gaussian. A plain `cv2.GaussianBlur` treats the border as a
   clamped edge, creating a discontinuity.
   **Fix:** use `pprlib.core.wrap_gauss(img, sigma)` (manual `copyMakeBorder`
   with `BORDER_WRAP`, then crop back) or `wrap_blur` for the box-blur case.
   `pprdif/channels.py` has its own `_wrap_gauss_np`.

3. **Mask perturbation that is not tapered at the border.** For autotile masks,
   noise must be multiplied by `edge_taper()`. Otherwise the border profile no
   longer matches the corner endpoints and G8's perimeter check fails (G1 can
   also show a step because the cut edge no longer wraps).

4. **Half-image illumination.** The procedural albedo lighting uses a periodic
   `sin(2π(x + y) + φ)` on purpose: both wavevector components must be whole
   cycles per tile. Do not replace it with a linear vignette or a fractional
   direction like `0.65y`.

5. **Diffusion VAE boundary.** Circular-padding the U-Net is not enough: the
   VAE's stride-2 `Downsample2D` appends a zero row and column and then runs
   an *unpadded* convolution, so its sampling phase starts at input index 2j
   (`diffusers/models/downsampling.py`). `make_circular_vae` keeps that
   module's own forward, convolution, weights and phase and changes only the
   extension to circular. `tests/test_periodicity.py` checks it against the
   original module on even and odd extents, and a rolled encode/decode checks
   that the encoder and decoder boundary is closed: they read outside the tile
   only through wrapped neighbours.

   That is all it establishes. A seam that survives in a *generated* tile is
   not evidence of a padding defect: the toroidal patch and the VAE phase are
   the fixed operators, while the content is drawn, so one tile can carry a
   boundary mismatch that a different noise draw does not. The augment
   selector (`forge/diffusion/augment.py:_augment_score`) ranks its two
   candidates by detail gain and hue/grain penalties, not by seam quality, so
   it does not prefer the cleaner boundary. Compare like with like as well: a
   raw-stage excess and the exported reference excess are different
   measurements and should not be quoted interchangeably.

Diagnostic that isolates the axis:

```python
import cv2, numpy as np
a = cv2.imread("output/materials/cavern/albedo.png")[..., ::-1].astype(np.float32)
g = a.mean(2)
for axis in (0, 1):
    edge = np.abs(np.take(g, 0, axis) - np.take(g, -1, axis)).mean()
    d = np.abs(np.diff(g, axis=axis)).ravel()
    print(axis, edge, np.percentile(d, 99.5), edge / np.percentile(d, 99.5))
```

---

## 2. G3/G4 will not converge (edge vs spectrum slope)

The two gates pull in opposite directions:

- **edge density** counts the fraction of pixels with Sobel magnitude > 38.
  It wants crisp boundaries, speckles, cracks.
- **spectrum slope** is a log–log fit of radial Fourier power over wavelengths
  ≈8–128 px. Broadband grain and mid-scale blobs *flatten* the slope (make it
  less negative); large smooth structures steepen it.

Consequences observed here:

- Adding dense fine grain (`fbm(..., 96, 4)`) raised edge density but moved
  water's slope from **-2.13** to **-2.08** and cavern's from **-3.14** to
  **-2.09** — i.e. the wrong way for G4.
- Adding crisp binary cluster contours produced edge 0.5–0.8 (far over the
  0.336 ceiling) and flattened the slope toward **-1.5**.

Practical strategy:

1. Establish the large-scale structure first (smooth blobs / cells). Measure
   the slope with no fine detail; it is the steepest you will get.
2. Add detail in **sparse, high-contrast** form (thin contour lines, a limited
   number of crisp chips) rather than dense low-amplitude grain. Sparse edges
   contribute little total spectral power but still cross the Sobel threshold.
3. Watch both numbers after every change. If edge is satisfied but slope is
   not, remove mid-scale (10–40 px) energy, not the smallest details.
4. For water specifically: the cell rims and the dark pools set the slope;
   sparkles are cheap edge density. Adjust rim width (`w_rim`) before adding
   grain.

Targets (see `reference_spec.json`): water slope **-2.966**, edge **0.567**;
cavern slope **-3.905**, edge **0.192**.

---

## 3. Water: the crest is not seamless

The reference water card has a dark sky band and a white foam crest near the
top. That is inherently non-periodic vertically: a crest at `y≈0.15` wraps to
a second dark band at the bottom.

The pipeline resolves this deliberately:

- `_render_water` produces a **seamless** caustic field (no sky band, no
  single crest) for the shipped channel.
- `water_display(albedo, seed)` overlays the crest and sky **for the contact
  sheet only**.
- `ppr_generate.py::water_card` calls the display variant for the material
  card.

Do not move the crest into the channel. G1 will fail (and the wrap will look
worse than the display card).

---

## 4. Palette adherence (G2)

- `ramp_entries_used < 6` means the image never gets close enough to some of
  the declared ramp stops. It is not enough for a stop to appear in a formula;
  it must be the **nearest** palette entry for ≥1% of pixels.
  Fix by widening the material's actual value range (deep shadow pools, hot
  highlights), or by adopting a stop that is currently skipped.
- `within_dE22 < 0.70` means too many pixels are outside the ramp's colour
  neighbourhood. Check for stray hues (e.g. a blue fog overlay on a warm
  pebble material).
- The diffusion finishing has dedicated deterministic passes for this:
  `palette_snap()` and `palette_entries_boost()` in `pprdif/channels.py`.

---

## 5. Emissive coverage (G7)

Coverage is `fraction of pixels with max(emissive) > 0.08`.

- Emitters (crystal, metal_ore, water) must be in **0.001–0.25**.
- Non-emitters must be **≤0.006** (effectively zero).
- Water has historically sat near the ceiling (0.24). Large halos and broad
  glow blobs are the usual cause; use small cores with fast falloff, and let
  the albedo carry the brightness.

---

## 6. Normals and AO (G5/G6)

- Normals must be unit length after decode; encode with `encode_normal`
  (`N*0.5+0.5`), never `to_u8(N)`.
- AO must correlate with **blurred height**. If you compute AO from a crack
  mask only, the correlation collapses. Use multi-scale cavity terms plus a
  broad height term (see `_bed_lighting`).
- Height is encoded with per-image `encode_gray`; do not assume absolute units
  survive the PNG round-trip.

---

## 7. The validation report is overwritten

`validate_ppr_assets.py` always writes `validation_report.json` and
`VALIDATION.md` at the repo root, regardless of `--out`. Validating
`output_diff` therefore destroys the report for `output/`. Copy the report
before switching trees, or read the relevant `VALIDATION.md` right after the
run. If you extend the reporter, record the validated tree path inside the
report and write a copy into `<out>/`.

---

## 8. Tests will not run

There is no `pytest` in the system interpreter or in `.venv`. The `tests/`
files are plain functions with no `__main__`. Use:

```bash
python3 tests/run_tests.py
```

The runner imports each module, calls every `test_*` function, and reports
pass/fail. The tests themselves avoid torch; they import `ppr_export_stylized`
and `pprdif.channels`, which are torch-free by design.

---

## 9. Diffusion-specific traps

- **VRAM:** SDXL-Turbo needs `variant="fp16"` + `torch_dtype=float16` +
  sequential CPU offload + attention slicing on 8 GB. Circularise the UNet
  before offload; never `.to("cuda")` after offload.
- **No `enable_vae_tiling`** on SDXL pipelines in diffusers 0.42 (attribute
  error).
- **Stage B must be torch-free.** It runs in worker processes; importing torch
  there defeats the overlap and can deadlock. Only `pprdif/models.py`,
  `sampler.py`, `schedule.py` (GPU submit) and the CLI touch torch.
- **Cache staleness:** `output_diff/cache/<m>_master.png` is the stage-A
  master. Changing prompts/strength without clearing the cache reuses the old
  images.
- **`--dry` requires `output/`.** It reuses procedural albedos; run
  `ppr_generate.py` first.
- **Seamless sampling:** the sampler circularises the UNet for wrap-consistent
  convolutions. Do not "simplify" that away; G1 will regress.

---

## 10. Reference crops and key collisions

- `ref_crops/` are crops of the design sheets; they can include sheet text,
  banners, and card borders. Those artifacts perturb edge/contrast statistics.
  Prefer interior crops that contain only the material.
- Sheet-2 measurements previously overwrote same-name sheet-1 keys in
  `reference_spec.json` (both used bare material names). Use a sheet prefix
  (`s2_*`, `s3_*`, `s4_*`) for new measurements and check for duplicates after
  `analyze_reference.py`.
- `pprdif` anchors img2img on **procedural canvases**, not on sheet crops,
  specifically to avoid text/border artifacts.

---

## 11. OpenCV / NumPy API notes for this environment

- OpenCV is 5.x: `BORDER_WRAP` is rejected for `Sobel`/`GaussianBlur`. Use the
  custom `sobel_wrap` / `wrap_gauss` helpers.
- SciPy is not available. Do not add `scipy.ndimage`; use NumPy/OpenCV.
- Numpy broadcasting: 2-D masks must be expanded with `[..., None]` before
  multiplying an RGB array. This produced several `operands could not be
  broadcast together` failures during development.
- Watch `np.float32` overflow in `exp(-(x/eps)**2)` when `eps` is tiny; clamp
  the exponent or the distance. A harmless-looking `RuntimeWarning: overflow`
  can hide a saturated (all-zero) mask.
