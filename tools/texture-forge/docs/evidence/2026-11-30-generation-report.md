# Generation report — 1024 backdrop cohort

Seed 11, SDXL-Turbo, 4 steps, guidance 1.0. Twelve backdrop colour textures at
1024², 11 mips, BC7. The approval unit is
[`2026-11-30-generation-report.json`](2026-11-30-generation-report.json): the 12
asset identities, generator identity, measured inventory, one signed
disposition, and the candidate publication digest. Per-texture hashes remain in
the cook record for provenance; they are not the permission.

## Result

- Generated, packed and cooked twice; the two runs are byte-identical.
- QA measured 12 of 12. The binary stencil edge fails `bilinear_edge_p99` and
  `trilinear_edge_p99`; the signed disposition accepts those rows as the
  stencil-edge compression artefact described in the release-r3 exception.
- `forge publish` installed the 12 DDS; `app.game --validate-worldgen
  --worldgen-profile=frontier` prepared 177 textures with no failure.

## Scope

Only the 12 backdrop DDS changed. Terrain textures, descriptors, materials and
the lighting contract are unchanged. The 512 stencils were replaced by 1024
ones derived from the same draws at preserved coverage and level.
