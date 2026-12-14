# Pipeline evidence — Material Maker sources, no PPR synthesis, compressed for the game

This document lists the evidence that backs three claims about the current
67-material pack:

1. every surface starts as a **community Material Maker graph**, not as art
   authored inside PPR;
2. PPR **does not re-render or synthesize** the textures; it normalizes the
   community exports and derives only channels the graph itself omits;
3. the maps are **lossily compressed once, for the game**, into the
   swap-contract DDS set, and the shipped content is verified against the
   source maps afterwards.

The whole chain can be re-checked with:

```bash
python3 kb/tools/verify_provenance.py
```

`kb/evidence/pipeline-provenance.txt` is the recorded output.

## Pipeline

```text
materialmaker.org graph (.ptex, read-only)
        │  run_export.py — Material Maker 1.8 patched CLI, Xvfb + lavapipe
        ▼
256² exports: albedo, normal, roughness, displace, occlusion (, emission, metal)
        │  import_community_maps.py — colour grade, composites, missing-channel derivation
        ▼
kb/community-generated/<id>/: 9 PNG channels + material.json provenance record
        │  skill/gates/run_gates.py — tiling, channel statistics, contact sheet
        ▼
gate-clean channel set
        │  pack_placeholders.py — Forge encode
        ▼
assets/worldgen/default/textures/: 4 DDS per set (BC7 sRGB / BC5 / BC7 ×2)
        │  verify_pack.py, check_coherence.py, qa_preview.py
        ▼
engine: pack.toml texture descriptors → bindless texture cache → GPU
```

## Evidence list

### 1. Every material points at a real community graph

- **Artifacts:** `kb/community-map.json` (67 entries),
  `kb/raw/ptex/<source_id>.ptex` (raw API download),
  `kb/community-sources/<source_id>.ptex` (seeded export graph; 45 files, 20 used),
  `kb/manifest.json` (per-source `ptex_sha256`, author, license).
- **Reproduce:** `python3 kb/tools/verify_provenance.py`
- **Observed:** 67/67 materials resolve to a manifest source; 0 missing
  sources; 0 raw-graph hash mismatches; 20 used sources have a seeded export
  graph (18 materials record `seed_applied: true`).

### 2. The graph used for the maps is the installed graph copy

- **Artifacts:** `kb/community-generated/<id>/<id>.ptex` (read-only copy next to
  the maps), `kb/community-generated/<id>/material.json` (`source_id`,
  `source_title`, `source_author`, `source_license`, `rendered_by`).
- **Reproduce:** the same verifier; or compare a copy by hand:
  `sha256sum kb/community-generated/crystal/crystal.ptex kb/community-sources/131.ptex`
- **Observed:** every installed graph copy is byte-identical to the graph the
  importer used; `rendered_by` is `material-maker-1.8-patched` for three sets
  with every channel from the export (`dirt`, `limestone`, `sandstone`) and
  `material-maker + fallback` for the other 64.

### 3. Licenses and attribution are recorded per source

- **Artifacts:** `kb/manifest.json` (`license`),
  `kb/community-generated/credits.md`, `kb/evidence/mm-port-credits.md`.
- **Reproduce:** `python3 kb/tools/verify_provenance.py`
- **Observed:** 63 materials use CC0 sources, three use CC-BY (`783`, `1416`,
  `720`) and one uses CC-BY-SA (`278`); each row carries id, title, author and
  license, and the evidence copy matches the generated credits table.

### 4. No PPR texture synthesis runs in the pack path

- **Artifacts:** `kb/tools/import_community_maps.py`,
  `kb/tools/pack_placeholders.py`,
  `assets/worldgen/default/materials.manifest.json` (`generator`),
  `kb/generated/` (legacy authored maps, retained as fallback provenance).
- **Reproduce:** read the `generator` field and the import logic; the pack
  manifest records
  `kb/community-map.json + Material Maker 1.8 patched Linux CLI`, and
  `pack_placeholders.py` only loads the importer's PNGs and calls the Forge
  encoder. The old procedural renderer (`kb/tools/stylized_materials.py`) is
  not invoked by the pack command.
- **Observed:** the albedo of 66/67 sets is the community export with a colour
  transform; the single authored albedo is the documented flat glass pane.
  Where a graph omits a channel, PPR derives it from that same set's albedo or
  height (`import_community_maps.py`, lines 491–509); the per-material
  `fallback_channels` list states exactly which channels were derived or
  defaulted (215 entries across 64 sets, mostly the neutral `metallic`/`emissive`
  contract defaults).

### 5. The community exports are what the game ships

- **Artifacts:** `kb/evidence/pack-verification.json` (`kb/tools/verify_pack.py`).
- **Reproduce:** `python3 kb/tools/verify_pack.py`
- **Observed:** 67/67 sets pass; the decoded installed DDS correlate with the
  source maps at albedo ≥ 0.9914, AO ≥ 0.9133, roughness ≥ 0.9273, height
  ≥ 0.9954, and the worst mean normal-direction error is 6.63°. Nothing in the
  shipped DDS comes from a different render.

### 6. Compression is the only lossy step, and its format is fixed

- **Artifacts:** `kb/tools/pack_placeholders.py`,
  `assets/worldgen/default/materials.manifest.json` (per-file `sha256`),
  `assets/worldgen/default/textures/`.
- **Reproduce:** `python3 kb/tools/verify_provenance.py`
- **Observed:** 268 material DDS, all 256² with 9 mips:
  `<id>.dds` BC7 sRGB (`DXGI_FORMAT_BC7_UNORM_SRGB`, 99),
  `<id>_normal.dds` BC5 octahedral (`BC5_UNORM`, 83),
  `arh_<id>.dds` and `mat_<id>.dds` BC7 linear (`BC7_UNORM`, 98).
  The pack also has 16 non-material DDS (12 world backgrounds at 1024²/11 mips
  and 4 shared lab/showcase maps); they are not material sets. Every manifest
  hash matches the file on disk (268/268). The shipped pack contains **only
  DDS** — no `.ptex` graphs and no source PNGs (`find assets/worldgen/default
  -name '*.ptex' -o -name '*.png'` returns nothing).

### 7. Per-material gates and cross-channel coherence

- **Artifacts:** `kb/community-generated/<id>/gates/gates.json` and
  `contact_sheet.png`; `kb/evidence/channel-coherence.{json,md}`.
- **Reproduce:**
  `python3 skill/gates/run_gates.py --stem <id> --maps-dir kb/community-generated/<id> --out-dir kb/community-generated/<id>/gates`
  and `python3 skill/gates/check_coherence.py --stem <id> --maps-dir kb/community-generated/<id> --textures-dir assets/worldgen/default/textures`
- **Observed:** gates 67/67 PASS (eight gas/glass sets use the documented
  `--allow-flat` exception); coherence 21 rows with zero violations.

### 8. The QA preview is decoded from the installed DDS, not from the authoring PNGs

- **Artifacts:** `kb/evidence/qa-preview.html`, `qa-preview.png`,
  `qa-preview-channels.png`, `qa-preview.json`.
- **Reproduce:**
  `IDS=$(python3 -c "import json; print(','.join(sorted(json.load(open('kb/community-map.json'))['materials'])))")`
  then
  `(cd tools/texture-forge && .venv/bin/python qa_preview.py --pack ../../assets/worldgen/default --exact --materials "$IDS" --out ../../kb/evidence/qa-preview.html)`
- **Observed:** `qa-preview.json` records `"source": "installed DDS decoded in
  memory"` and 67 materials / 670 channel images; the images therefore show the
  compressed, game-ready content.

### 9. The engine consumes the compressed DDS through the pack contract

- **Artifacts:** `assets/worldgen/default/pack.toml` (texture descriptors),
  `assets/worldgen/default/textures/*.toml` (`source = "textures/<name>.dds"`),
  `kb/evidence/game-acceptance.txt`.
- **Reproduce:**
  `out/build/clang-rel/game/app.game --validate-worldgen --worldgen-root="$PWD/assets/worldgen/default" --worldgen-profile=frontier`
  and `--worldgen-acceptance`
- **Observed:** frontier 228, hollows 228, lighting_showcase 238,
  lighting_lab 232 prepared textures; acceptance PASS with 376 texture entries
  (sand and snow share one normal map, so the bindless cache dedupes it);
  frontier and showcase GPU captures in `kb/evidence/game-*.png`.

### 10. One-command provenance audit

- **Command:** `python3 kb/tools/verify_provenance.py`
- **Recorded output:** `kb/evidence/pipeline-provenance.txt`
- **Observed:** `provenance: PASS` — 67 materials, 0 missing sources, 0 graph or
  DDS-manifest hash mismatches, 67/67 decoded-DDS/source verification, QA
  preview coverage 67.
