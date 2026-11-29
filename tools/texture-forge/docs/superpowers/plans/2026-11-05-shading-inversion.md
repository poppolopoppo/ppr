# Shading-inversion height/normal — implementation plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:executing-plans (native
> execution; user asked for implementation + new images in-session). Steps use
> checkbox (`- [ ]`) syntax for tracking.

**Goal:** Replace the analytic DoG height with a shading-inversion solve: per
material, recover a periodic height whose Lambertian relighting of the flat
albedo reproduces the detailed pre-flatten source, gated objectively.

**Architecture:** New solver module `pprdif/shading_inversion.py` (numpy/FFT,
toroidal). Exporter computes `(I, ρ)` per material at 128 (the shipped size),
solves height, compares relight-vs-source correlation against the current v6
height, and adopts the solved height when the objective gate passes (phase-1
materials always evaluated, others gate-only). All height-derived channels
consume the adopted height.

**Tech Stack:** numpy, OpenCV, existing `pprdif.channels` helpers
(`normal_from_height`, `sobel_wrap`, `_wrap_gauss_np`).

**Spec:** `docs/superpowers/specs/2026-11-05-shading-inversion-design.md`

## Global Constraints

- Shipped albedo/opacity/emissive/roughness/transmittance/fog byte-identical.
- Deterministic export (two `--no-gpu` runs bit-identical).
- Default pack untouched (0/682 files changed); fingerprint `6dbee66b47a65ebc`.
- Toroidal only: `np.roll`/FFT/`_wrap_gauss_np`; never `cv2.resize` at tile seams.
- Height/ao/cavity/wetness/material_id/normal derive from the same adopted height.
- No new dependencies; solver CPU-only.

## Review Focus

- Flat-shaded materials (gases) must not gain fake relief — gate keeps v6.
- Cast shadows/speculars in `I` must not become grooves — robust loss downweights.
- Seams at 3×3 tile junctions — all solver ops periodic; verify edge ratio.
- Phase-1 crystal/salt shard boundaries must align with albedo (same source pair).
- Export runtime stays sane (< ~10 min for the pack).

---

### Task 1: shading-inversion solver module

**Files:** Create `pprdif/shading_inversion.py`; test `tests/test_shading_inversion.py`.

**Interfaces (produces):**
- `fit_shading(I_lum: np.ndarray, rho_lum: np.ndarray) -> ShadingFit`
  where `ShadingFit(corr: float, light: tuple[float,float,float], ambient: float,
  gamma: float, relight: np.ndarray)`
- `solve_height(I: np.ndarray, rho: np.ndarray, h_init: np.ndarray,
  iters: int = 160, lr: float = 0.05) -> np.ndarray`
- `relight_corr(h: np.ndarray, I: np.ndarray, rho: np.ndarray) -> float`
- `normal_of(h: np.ndarray) -> np.ndarray` (unit, `[-gx,-gy,1]` convention)

- [x] **Step 1: failing synthetic test** — build a known toroidal height
  (sum of fixed sinusoids), light `(0.45, 0.35, 0.82)`, ambient `0.18`, gamma 1;
  `I = clip(rho * shade)`. Assert `relight_corr(solve_height(...), I, rho) > 0.95`
  and recovered light cosine > 0.9. Also assert roll-invariance of the solution
  (mean |Δ| < 1e-2 under `np.roll`).
- [x] **Step 2: run, expect import/attribute failure.**
- [x] **Step 3: implement solver** — shade `= a + (1-a)*clip(n·l,0,1)^g`;
  alternating robust (Huber) light fit via IRLS and Adam over `h` with analytic
  gradient through `sobel_wrap` + Laplacian smoothness; all ops periodic.
- [x] **Step 4: run, expect PASS.**
- [x] **Step 5: commit** (skip: workspace not a git repo; record in plan).

### Task 2: wire solved height through channel derivation

**Files:** Modify `pprdif/channels.py` (`height_from_albedo` unchanged for
fallback; add `height_from_pair(I, rho, h_init)`), `ppr_export_stylized.py`
(`normal_rgba`, `ao_data`, `cavity_data`, `height_data`, `material_id_data`,
`write_extras`, `export_material`).

**Interfaces:**
- `normal_rgba(..., h: Optional[np.ndarray] = None)` uses `h` when given.
- `height_data(alb, h=None)`, `ao_data(alb, h=None)`, `cavity_data(alb, h=None)`,
  `material_id_data(alb, h=None)`, `write_extras(name, alb, ..., h=None)`.
- `adopt_height(name, I128, rho128, h_v6) -> (h, info)` implementing the gate:
  compute `c = relight_corr(h_solved)`, `c0 = relight_corr(h_v6)`; adopt solved
  if `name in PHASE1 and c >= 0.5` or `c >= c0 + 0.10 and c >= 0.5`; else v6.
  Log per-material row to `output_stylized/shading_inversion_report.json`.

- [x] **Step 1: failing test** — stub I/rho from a synthetic material; assert
  `adopt_height` returns solved height when corr above margin, v6 otherwise.
- [x] **Step 2: run, expect failure.**
- [x] **Step 3: implement wiring + caching** (`_SHADING_CACHE`, `_HEIGHT_CACHE`
  keyed on both images' hashes).
- [x] **Step 4: run, expect PASS.**
- [x] **Step 5: export phase-1 dry run** for 3 materials, compare viewer
  screenshots (crystals/salt read faceted).

### Task 3: full export + verification chain

- [x] **Step 1:** `.venv/bin/python ppr_export_stylized.py --no-gpu`
- [x] **Step 2:** verify changed files = subset of 63×6 height-derived channels;
  albedo/opacity/etc unchanged; default 0/682.
- [x] **Step 3:** re-export; assert bit-identical pack.
- [x] **Step 4:** `app.game --validate-worldgen` fingerprint `6dbee66b47a65ebc`.
- [x] **Step 5:** regenerate `output_stylized/preview.html`; headless screenshots
  of uranium_ore/emerald/salt/basalt; engine GPU closeups re-run.

### Task 4: QA artifacts + documentation

- [x] **Step 1:** `output_stylized/qa_shading_inversion.png` — rows per material:
  source `I` · current relit · solved relit · solved height.
- [x] **Step 2:** append CHANGES_PPR.md v10 section (method, gate, evidence).
- [x] **Step 3:** refresh `qa_normal_depth.png` against the new normals.
