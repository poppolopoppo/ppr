# Agent guide — continuing this pipeline

> Historical provider documentation. For current authoring, see [Texture Forge](../README.md).

You are continuing a working asset pipeline. The most common failure mode is
not bad code; it is **optimising a metric while breaking the contract** or
**claiming success without running the validator**. Follow this protocol.

## 0. Read first

1. `docs/README.md` (status + index).
2. `docs/VALIDATION.md` (what "done" means and the current measurable state).
3. `docs/ARCHITECTURE.md` (contracts you must not fork).
4. The relevant section of `docs/EXTENDING.md`.
5. `docs/TROUBLESHOOTING.md` before you debug a gate.

## 1. Establish a baseline (always)

```bash
python3 ppr_generate.py && python3 validate_ppr_assets.py --out output
# or, for the diffusion backend:
python3 ppr_generate_diff.py --dry --quick
python3 validate_ppr_assets.py --out output_diff
```

Record the gate table and the per-material rows. Do not start editing before
you know which gates currently fail and why. The workspace may be mid-tuning;
`docs/README.md` states the last measured status.

## 2. Respect edit ownership

| Area | Files | Rule |
|---|---|---|
| Procedural synthesis | `pprlib/core.py` | Material renderers share helpers. Changing `_pebble_field`, `_bed_lighting` or `_bed_albedo` re-renders **five** materials. Prefer `MaterialSpec` fields or `spec.extra` knobs. |
| Diffusion synthesis | `pprdif/models.py`, `sampler.py`, `prompting.py` | Torch may be imported only here and in `schedule.py` (GPU submit). |
| Diffusion finishing | `pprdif/channels.py`, `shading_inversion.py` | Must stay deterministic and torch-free. It owns gate closure; do not make it "creative". |
| Shared chassis | `autotile.py`, `bombing.py`, `scenes.py`, `sheets.py` | Do not change the tile/manifest contract without updating G8/G11. |
| Gates | `validate_ppr_assets.py`, `DESIGN_GATES.md` | Thresholds are the reference. You may add evidence detail; you may not relax a threshold to pass. |
| Reference data | `analyze_reference.py`, `reference_spec.json`, `ref_crops/` | Regenerating these changes every G2–G4 target. Prefix new keys by sheet. |
| Docs | `docs/`, root `README.md` | Update when a contract or status changes. |

Never edit files outside this repository to make a test pass. Never commit
generated trees (`output/`, `output_diff/`, `.models/`, `.venv/`).

## 3. One mechanism per change

- Change one knob/function at a time.
- Re-measure with the smallest reproduction that covers the gate:
  ```python
  from pprlib.core import render_material
  from pprlib import quality
  a = render_material("water", 512, 7)["albedo"]
  print(quality.measure((a * 255).astype("uint8")))
  ```
- Only then run the full pipeline + validator.
- If you cannot explain the mechanism in one sentence, you do not understand
  the change yet; investigate before keeping it.

## 4. The gates are a contract, not a scoreboard

- A gate passes only when the validator exits 0 with that gate `pass: true`.
- A gate that passes for the wrong reason (e.g. blurring everything until the
  seam metric is happy, or deleting a channel so G7 skips it) is a regression.
- Do not special-case the validator, the metric functions, or the sheet
  renderer to hide a synthesis problem.
- If the reference itself is wrong (bad crop, text artifacts, duplicate keys),
  fix the **measurement** and justify it in `DESIGN_GATES.md`; then update both
  pipelines.

## 5. Known hotspots (do not re-litigate)

- **Seams:** any absolute `x`/`y` gradient, unwrapped blur, or un-tapered mask
  noise. See `docs/TROUBLESHOOTING.md` §1. The current procedural
  `cavern/albedo` seam is exactly this.
- **Spectrum vs edge:** dense grain flattens the slope; sparse crisp contour
  lines add edge cheaply. See §2. Do not add broadband noise to fix G3; it
  breaks G4.
- **Water crest:** display-only. The shipped channel stays seamless. §3.
- **Emissive coverage ceiling 0.25:** water and crystal sit closest; halos are
  the usual culprit. §5.
- **Report overwrite:** the root report reflects the last `--out` validated. §7.
- **No pytest / no SciPy / OpenCV 5:** use `tests/run_tests.py`, NumPy/OpenCV,
  and `wrap_gauss`/`sobel_wrap`. §§8, 11.

## 6. Parallel work

If multiple agents work at once:

- Give each agent an **isolated copy** of the repo (as done in this session),
  and assign non-overlapping material/functions.
- Require each agent to return: final knob values, the exact diff scope, and
  validator evidence for its material.
- The parent merges only disjoint function/spec blocks, then re-runs both
  pipelines and the full validator. Never assume a per-agent green run composes
  into a green tree.
- Background agents can fail for quota reasons; their sessions may return an
  error with no result. Treat that as "no work merged", not as success.

## 7. Definition of done

You may say "done" only with all of the following:

1. `python3 ppr_generate.py` exits 0.
2. `python3 validate_ppr_assets.py --out output` exits 0 with the expected gate
   count (currently the procedural tree is 7/11 and must be fixed to 11/11
   before claiming the procedural pipeline is done).
3. If diffusion was touched: `python3 ppr_generate_diff.py --dry --quick` and
   `python3 validate_ppr_assets.py --out output_diff` both pass, with the
   evidence pasted.
4. `python3 tests/run_tests.py` passes.
5. The contact sheets visually show the change without overflow or unreadable
   type.
6. `docs/README.md`, `docs/VALIDATION.md` (status), and any changed contract in
   `docs/ARCHITECTURE.md` are updated.

Report commands and observed output, not intentions. A claim without evidence
does not count.

## 8. Suggested next work (highest value first)

1. **Restore procedural G1:** replace the non-periodic vertical gradient in
   `_render_cavern` with a wrapped/periodic term; re-run. This is a small,
   well-understood fix.
2. **Restore procedural G2/G3/G4:** water ramp entries + edge/slope; cavern
   ramp entry + sparse edge detail. Use the measurement loop; do not add
   broadband grain.
3. **Keep both backends green:** after procedural is 11/11, re-run the
   diffusion dry pass to confirm the shared chassis did not move.
4. **Optional:** make the validator write its report into the validated output
   directory (and record the tree path) to end the overwrite footgun.
