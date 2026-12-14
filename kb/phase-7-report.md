# Phase 7 checkpoint — placeholders and swap contract

> **Post-phase update (2026-12-07):** the installed DDS were later replaced by
> community-derived maps from CC0 Material Maker graphs. The fallback sets remain
> in `kb/generated/`; see `kb/community-generated/` and `kb/final-report.md`.


## What was done

- Wrote `kb/tools/pack_placeholders.py`.
- Packed each generated map set through Forge’s native encoder:
  - colour → BC7 sRGB (`DXGI 99`),
  - normal → BC5 octahedral (`DXGI 83`),
  - ARH → BC7 linear RGBA (`DXGI 98`),
  - MAT → BC7 linear RGBA (`DXGI 98`).
- Installed the stable swap-contract filenames under
  `assets/worldgen/default/textures/`:
  `<id>.dds`, `<id>_normal.dds`, `arh_<id>.dds`, `mat_<id>.dds`.
- Backed up the previous textures under `kb/backup-textures/`.
- Set placeholder `color_rgba` to white (preserving particle alpha for water and
  magma) so the runtime `tint × albedo` composite does not double-tint the
  Material Maker-style colour.
- Wrote:
  - `assets/worldgen/default/materials.manifest.json`
  - `assets/materials.manifest`
  - `kb/generated/<id>/material.json`
  - `kb/generated/<id>/<id>.ptex` (closest recipe graph)
  - `kb/generated/<id>/contact_sheet.png`
  - `kb/generated/<id>/gates.json`

## Counts

- Materials installed: **25**.
- DDS files: **100** (25 × 4).
- Header/layout check: **100 / 100** at 256², 9 mips, correct DXGI role.
- Descriptor changes: 25 × `color_rgba` only.
- Backups: 100 previous DDS files.

## Evidence

- `forge.cook.dds.parse` on all 100 files: no failures.
- BC5 octahedral decode of `sandstone_normal.dds` vs source:
  mean normal `(-0.003, -0.003, 0.979)`, angular mean error **0.76°**.
- ARH channel comparison on sandstone: AO corr 0.985, roughness corr 0.969,
  height corr 0.999.
- Crystal ARH alpha vs emissive max: corr **0.9996**.
- Copper MAT red vs metallic mask: corr **0.9999**.
- Forge measurement at 256²:
  - colour mean error ~2.2e-4, edge p99 0.0093;
  - normal mean error ~9.4e-5, edge p99 1.01°;
  - ARH mean error ~2.3e-5/4.6e-5/1.6e-4/0, roughness p99 0.022.

## Problems and decisions

- The previous descriptors were pre-cutover; this phase only changes tint and
  installed DDS, leaving IDs, paths, channel layout and registration intact.
- Water and magma are particle representations; their colour/normal are used by
  the particle path, while the shared `arh_`/`mat_` maps also feed the showcase
  aliases.

## Next step

Phase 8: load the pack in the game and verify real terrain display.