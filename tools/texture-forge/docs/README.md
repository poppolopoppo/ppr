# PPR texture pipeline — documentation

> Historical provider documentation. For current authoring, see [Texture Forge](../README.md).

These records describe the imported provider checkout and its standalone
experiments. The old exporter and its pack layout are historical; current
Forge work uses the runtime `default` pack's inventory in a final-schema
scratch copy.

| Document | Read it when |
|---|---|
| [ARCHITECTURE.md](ARCHITECTURE.md) | You need to know how the two backends fit together, what every module owns, and the exact data contracts. |
| [EXTENDING.md](EXTENDING.md) | You are adding a material, channel, transition case, module, sheet section, or reference sheet. |
| [VALIDATION.md](VALIDATION.md) | You are running or interpreting the G1–G11 gates, or you are tempted to change a threshold. |
| [OPERATIONS.md](OPERATIONS.md) | You need the current Forge native tools. |
| [TROUBLESHOOTING.md](TROUBLESHOOTING.md) | A gate regressed, a seam appeared, the spectrum slope will not converge, or the diffusion run will not fit in VRAM. |
| [AGENT_GUIDE.md](AGENT_GUIDE.md) | You are an autonomous agent continuing this work. Read this before editing anything. |
| [PPR `AGENTS.md`](../../../AGENTS.md) | Current repository-wide engineering contract. |

Related design records (not maintained as part of this guide set):

- `docs/design-diffusion-rebuild.md` — diffusion rebuild design and
  concurrency model.
- `docs/superpowers/specs/2026-11-05-shading-inversion-design.md` and
  `docs/superpowers/plans/2026-11-05-shading-inversion.md` — the shading
  inversion solver used for height/normal recovery (`pprdif/shading_inversion.py`).
- `CHANGES_PPR.md` — diffusion rebuild change log.
- `DESIGN_GATES.md` — gate derivation.

## The one-paragraph version

`pprlib/` is the synthesis-agnostic chassis: material recipes and procedural
renderers, marching-squares masks, texture bombing, environment modules,
contact-sheet compositors, and the shared image metrics. `reference_spec.json`
measures all three reference sheets (21 named material/crop entries); the core
asset contract mints seven of them (`sediment`, `clay`, `dark_rock`,
`metal_ore`, `crystal`, `cavern`, `water`). Sheet-3 families (`muck`,
`refined_carbon`, `rusted_ore`, `halite`, `water_3`, plus zooms) are measured
and ready to be promoted; see EXTENDING §7. `ppr_generate.py`
drives that chassis procedurally. `pprdif/` + `ppr_generate_diff.py` replace
only the *albedo synthesis* with local SDXL-Turbo img2img, then reuse the same
chassis for channels, tiles, bombing, modules and sheets.

`ppr_export_stylized.py` is a THIRD path, not just an export step: it builds
the historical stylized prototype (aliased materials, vein ores, faceted gem
solids, retint/wear, local augment, deterministic finishing). Its stage ordering
was part of the design: host shaping
and gem crystals are painted BEFORE the augment; ore veins, the gem boundary
apron and all modelled relief are applied AFTER it, because the diffusion
model blends away procedural merge features. Read the stage table in
`docs/superpowers/specs/2026-11-12-gem-crystal-solids-design.md` before
changing the order. `validate_ppr_assets.py`
measures either output tree against `reference_spec.json` with the G1–G11
contract. Both backends write the same filenames and manifest shape, so
downstream tooling does not care which one produced a tree.

## Status at the time of writing (measured, not aspirational)

- `output_diff/` (diffusion): **11/11 gates passing** — SDXL-Turbo, 3 steps,
  guidance 0.7, img2img strength 0.55, 74.9 s on the local RTX 2080.
- `output/` (procedural): **7/11**. G1 fails on `cavern/albedo` (seam ratio
  31.0, caused by a non-periodic vertical light gradient in
  `_render_cavern`); G2 fails on `water` (4/6 ramp entries) and `cavern`
  (5/6); G3 fails on `cavern` (edge density 0.0) and `water` (edge ratio
  0.48); G4 fails on `water` (slope delta 0.888). Cavern's slope delta is
  0.631 (inside the 0.70 limit) but its G3 edge failure keeps the material out
  of the envelope.
  This is an in-progress tuning state, documented in
  [VALIDATION.md](VALIDATION.md) and [TROUBLESHOOTING.md](TROUBLESHOOTING.md).
- The gate report at the repo root is overwritten by *whichever* output tree
  was validated last. See the caveat in [VALIDATION.md](VALIDATION.md). Both
  snapshots are archived in [`evidence/`](evidence/README.md).
