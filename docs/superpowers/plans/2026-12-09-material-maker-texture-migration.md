# Material Maker Texture Migration Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Migrate all game texture art to community Material Maker graphs through Texture Forge, starting with the 67-material reference release from `main`, and restore its world lighting intent.

**Architecture:** Material Maker renders community graphs; Texture Forge owns PPR's Python export adapter, normalization, import, packing, encoding, QA, and publication. Keep the sealed lossless export boundary inside that one tool. The game loads the published textures and appearance data through their existing consumers and does not depend on the authoring toolchain.

**Tech stack:** Material Maker 1.8 patched Linux CLI, Python 3.10+ and existing Forge image dependencies, the native Forge DDS encoder/measurer, TOML asset descriptors, C++/Slang runtime validation.

**Spec:** The acceptance contract and release stages below, and [Worldgen Scale and Variety](2026-12-09-worldgen-scale-and-variety.md) for the separate procedural-world review. These are proposed plans.

## What the evidence changes

The source checkout accessible on this host is `/home/bek/Projects/ppr`. Its `main` HEAD is `53811f0b51d4ad8146594d79261b6c50d67f71ad`, but the Material Maker set is in its working tree. A commit SHA alone cannot identify the release. I reran `python3 kb/tools/verify_provenance.py` there; it reported `provenance: PASS`, with 67 materials and 67 decoded-DDS checks recorded.

The two HTML files cover different inventories. `main`'s `kb/evidence/qa-preview.html` is the curated 67-set release. The branch's full `installed-dds-preview.html` lists 106 entries: all 67 matching names plus **35 Lab and four Showcase entries**. Matching a name confirms only that there is a row to compare. I regenerated `out/taau-pre-merge-review/material-backport/installed-dds-preview-main-67.html` using the exact reference selection and order, and recorded a decoded-channel comparison in the adjacent `main-preview-comparison.json`.

All 67 reference albedos match the source checkout's decoded DDS. On the branch, **14 albedos and normals match; 50 differ in decoded pixels at the same size, and three Showcase sets are still 128² versus 256² on `main`**. Those 53 still use their pre-import bytes. **63 rows also differ in preview tint and 34 in scalar roughness.** Matching DDS therefore do not imply matching lit appearance: granite retains the branch tint, and uranium uses the same albedo, normal and ARH data but still displays zero authored emission. The two viewers also differ in roughness-reference calculation and available shader inputs. The previous import covered a subset of the reference art and did not verify comparable lit views.

| Source input | SHA-256 |
|---|---|
| `kb/evidence/qa-preview.html` | `b6665c69ba6dcb71ecb7451f568529e727e2732577b029bed62061e4a9ce2a7b` |
| `kb/community-map.json` | `eab5be56adf0c457c84122ef46fabcbedf4e23a953971010e46b79ff433aa452` |
| `assets/worldgen/default/materials.manifest.json` | `6f6b03cdb34997178324b38bd37d87915813757197e3ee4e0ce1a9e4613bc58e` |
| `kb/evidence/pack-verification.json` | `cf4f38ad7d8b1cb2a8ed2ff96e3708893d2406b93c653d1d70c43cfc6ea663fb` |

`pipeline-evidence.md` describes the source chain. The source ships four encoded files per set, but the 67 material descriptors actually bind **67 albedos, 67 normals, 47 ARHs, and 47 MATs**. Its preview can show maps via filename fallback. The destination renderer supports albedo, normal, and ARH only. The migration must match the source's supported art and explicitly account for each binding and each approximation; neither copying all 268 files nor comparing HTML alone proves that the game uses the art.

The previous worldgen work is a separate baseline. All six seed-42 generation replays matched their terrain/output checksums and diagnostic maps. Ten of twelve affected CTest entries passed. Both Frontier pressure tests stopped at the old exact `13044` starting-particle assertion, before exercising stability. Keep that failure visible during migration; it is a separate fixture issue, not evidence for or against the texture cook.

## Global constraints

- Inventory and migrate **every game-consumed authored texture**, including Default, Stylized, backgrounds, shared textures, and standalone or embedded mesh images. The 67 named Default materials and the user-linked preview are the first visual benchmark, not the coverage limit. Account separately for test-only fixtures, runtime-generated images (font atlases, render targets, lookup data), and staged but unreferenced files; these are not production texture art.
- Preserve material IDs, transport, IOR, particle alpha/absorption, the 128-byte palette, 1× path, native 4× depth/coverage, optical blend order, and ghost-free reveals. Keep the existing selected uranium DDS triplet byte-identical. Keep rule and geometry changes in the separate worldgen plan so art comparisons can use an unchanged layout.
- Pin a fixed Lighting Lab regression control with its original bytes, parameters, and per-world numeric IDs. Isolate that baseline from production art. Any authored Lab texture that is part of the shipped game belongs in the migration inventory; qualify Material Maker equivalents against the control before swapping them. Treat neutral calibration assets as explicit non-art inputs rather than replacing them with decoration.
- For this cohort, material DDS are 256×256 with a complete nine-level chain: BC7 sRGB albedo (99), upper-hemisphere octahedral BC5 normal (83), linear BC7 ARH (98), with AO/roughness/height/emissive mask in RGBA. Backgrounds retain their separate policy. No runtime MAT/anisotropy/transmittance/absorption-atlas port in this plan.
- Consider community samples under **any license**, with no CC0-only shortlist. Record the original terms, graph and derivative redistribution rights, attribution/notice requirements, and any separate permission. Track export and packaging eligibility separately; a reusable texture and its source graph may have different rights. Take ambiguous or restricted candidates through a rights decision before shipping or archiving; obtain permission or choose another community sample rather than silently treating all downloads as redistributable. Preserve the CC-BY and CC-BY-SA obligations already in the 67-set release. Retain flat glass as an explicit reference exception; qualify a community-graph equivalent if it is replaced.
- Do not write to the source checkout, merge, or push. Preserve unrelated work and Stylized's gameplay behavior while replacing its art. Runtime and CI packaging must work offline from the committed payloads. Native profiling, if requested, remains restricted to the approved DeepSeek V4.1 Flash setup and archived uncapped Vulkan Lighting Lab at actual 2560×1440/P3.

## Approaches

| Option | Trade-off |
|---|---|
| Re-cook all 67 before the first migration | Exercises the future pipeline immediately, but another lossy encode changes the visual reference and can repeat the incomplete-import failure. |
| Port the source pipeline and its four-map runtime wholesale | Closest to main's complete shading, but changes the renderer and optical contract. Too broad for this branch. |
| **Recommended: adopt source-verified DDS first, integrate the adapter into Forge, then migrate by consumer** | Preserves approved reference pixels where the branch supports them. Separates the reference art, renderer-sensitive decisions, and folder moves from new authoring for backgrounds, Stylized, and mesh textures. |

Reuse `forge import-maps`, `pack`, `cook`, `validate`, `publish`, and `recover`. Put a single high-level build command over the same functions, separate from publication. Adapt the useful evidence checks from `kb` into one pack-aware audit; keep the incoming scripts as evidence until the replacement reproduces their claims.

## Proposed folder ownership

```text
art/materials/material-maker/
  sources.lock.json                 # source ID, licenses, digests, archive locations
  recipes/                          # per-material graph/seed/grade/derived-channel decisions
  LICENSES/                         # actual notices and redistribution terms
tools/texture-forge/
  forge/                            # import, ARH pack, cook, QA, publish/recover
    material_maker/                 # pinned CLI invocation, recipes, normalized exports
  material-maker/patches/           # external CLI patch and build provenance
  encode/                           # existing native encoder and mip measurer
  tests/                            # existing tests plus import/audit/binding cases
assets/worldgen/default/
  pack.toml, materials/, ...         # same manifest ownership and stable asset identities
  textures/{materials,fixtures,backgrounds}/
  material-maker.provenance.json     # one installed runtime receipt and attribution index
assets/worldgen/stylized/             # separate pack; same Forge workflow and receipt
assets/{textures,meshes}/             # existing shared/mesh consumer roots
out/materials/<run>/
  sources/, exports/, imported/, packed/, cooked/, candidate/, evidence/
```

Track recipes and source locks. Keep reproducible, licensed inputs in a durable hash-addressed archive available to an offline rebuild; keep local materializations under `out/`. An upstream URL alone is not archival. Do not copy the full `kb/` download tree, duplicate graph copies, legacy generated maps, backups, HTML, or tool binaries into runtime assets. Keep supported experimental/legacy uses with their tests until their callers have migrated. Preserve texture asset keys when tidying each pack; keep the mesh loader's asset-relative URI contract intact.

Proposed public workflow after cleanup (new commands are marked by their signatures in Tasks 3–4):

```sh
forge export-material-maker --lock art/materials/material-maker/sources.lock.json \
  --recipes art/materials/material-maker/recipes --source-archive out/materials/release/sources \
  --out out/materials/release/exports
forge build --pack-root assets/worldgen/default --exports out/materials/release/exports \
  --out out/materials/release
forge publish --pack-root assets/worldgen/default \
  --candidate-dir out/materials/release/candidate --qa-report out/materials/release/qa.json
forge audit --pack-root assets/worldgen/default \
  --lock art/materials/material-maker/sources.lock.json \
  --source-archive out/materials/release/sources --out out/materials/release/evidence
```

`build` seals a named inventory, builds it, and produces its approval. A publication that removes files passes the identical explicit removal list to approval and publish. `audit` resolves the installed bindings and emits the preview and an evidence report; it never synthesizes or changes textures. Without a local source archive, it reports installed verification only, never full-chain verification. A targeted edit reports its selection explicitly and cannot masquerade as full release approval.

## Review focus

- A correct file exists under the wrong binding, or an orphan ARH/MAT looks active in preview. Resolve and compare actual role bindings.
- A production material shares a map or descriptor with the fixed Lab. Preserve the fixture's distinct dependency closure and catch binding drift.
- A source DDS looks like the reference at mip zero but uses invalid formats, truncated mips, or unapproved data. Validate the entire payload and exact approval.
- A source `.ptex`, donor, seed, license, tool digest, or receipt channel is missing or stale. Reproduce from a clean workspace and fail closed.
- A new emitter looks bright in a thumbnail but does not light a receiver, or alters blend ordering. Verify incoming light and coverage independently in the engine.

## Task 1 — Seal the source and build a binding inventory

**Files:** `art/materials/material-maker/sources.lock.json`; migration run artifacts under `out/materials/<run>/evidence/`. Reference `kb/evidence/pipeline-evidence.md`, `kb/tools/verify_provenance.py`, `kb/tools/verify_pack.py`, `kb/community-map.json`, raw and seeded graphs, generated `material.json`, and the four SHA-256 witnesses above.

- [ ] Copy the source manifests and role payloads into a read-only input snapshot. Record raw and export graph hashes independently, donor/recipe hashes, seed, exporter build identity, per-channel origins, all actual file and evidence hashes, and the legal notices. Check the original source audit and recompute the DDS/source verification; the existing provenance script reads the recorded verification and preview summaries, so a `PASS` alone does not bind the HTML pixels to today's DDS.
- [ ] Resolve `World → palette key/ID → material → role → registered texture → relative DDS` on both branches. Emit one comparison row per named material and consumed role, with the old hash, source hash, achieved hash, sharing, and migration decision (`exact`, `adapted`, or `fixture-only`). Record unbound source files and unsupported roles separately.
- [ ] Expand that inventory from actual runtime entry points: `game/CMakeLists.txt`, `cmake/StageWorldgen.cmake`, both pack manifests, direct shared texture references, and the GLB/glTF image slots reached through `lib/engine/mesh/Mesh.Convert.cpp`. Current manifests register 199 Default textures and 194 Stylized textures; the Stylized registrations point at legacy PNGs. Counts are registration baselines, not proof of distinct or used payloads. For every game-consumed image record consumer, role, binding or URI, format, dimensions, color space and sampling, sharing, and the planned recipe or non-art classification. Include embedded images and secondary roles such as normal, ORM and emissive where the mesh consumes them.
- [ ] Verify both preview inventories before comparing art. Generate the same ordered 67 rows from each pack by exact material selection, independent of the 39 extra fixture and showcase rows. Record missing/extra/duplicate keys, decoded role differences, dimensions, and appearance settings separately. Verify 67 decoded source albedo matches and the copied inventory's roles and complete mip chains. Introduce a wrong binding and an orphan map in scratch: both must be visible to the audit, with no preview fallback.
- [ ] Pin the baseline fixed Lab palette and texture byte closure before asset edits. Include direct normalized keys `clear_quartz`, `ice`, `polluted_ice`, `crystal`, `sand`, `water`, `oxygen`, `snow`, and `steam` from `game/colony/WorldGen.LightingLab.cpp`, plus its dedicated `lab_*` rows and shared showcase aliases. Keep baseline captures and provenance as read-only inputs.

## Task 2 — Migrate the full reference pack and qualify emission

**Files:** `assets/worldgen/default/{pack.toml,materials/,textures/,worlds/asset-lighting_lab.toml,PROVENANCE.md,material-maker.provenance.json}`; `game/colony/Content.Descriptors.Tests.cpp`, `game/colony/WorldGen.LightingLab.Tests.cpp` and the existing render test entry points. Use a staged candidate of the current pack; do not overwrite the shipping tree while comparisons are in flight.

- [ ] Stage the 67 production sets from the sealed source DDS. Adopt source-bound albedo/normal/ARH exact bytes wherever compatible. Verify opaque albedos and normals by hash and preview pixels. Do not import a MAT or turn an unbound fallback image into a runtime binding. Retain calibrated branch-only liquid ARH where needed. Keep the adapted magma-rock ARH until an equivalent replacement is proven. Every departure has a measured per-role reason and a render witness.
- [ ] Split shared fixtures before replacing any protected bytes. Keep the old image binding on a fixture-only texture where the descriptor is already distinct. For materials used directly by the Lab, bind a fixture-only material asset to the **same palette key and numeric ID**; `Content.Assembly.cpp` assembles by `binding.m_key` and `m_id`. The attributes and bytes of the control scene must match baseline. Check renderer aliases on the Lighting Showcase separately; adapt intentional production appearance there without accidentally replacing its controls. Prove the pack still fits the 72 KiB manifest read cap. If registrations do not fit, propose a bounded, reviewed content-limit change; do not remove coverage or bypass a check to fit.
- [ ] Import source-compatible appearance field by field. Use the source tint where the material permits it; for blends retain authored alpha, transport and IOR, and verify effective sampled coverage at mip levels used in play. Verify shared palette changes against dug-solid appearance and categorical readability. Carry scalar roughness, metallic, and normal scale only where they approximate supported source shading; document where MAT-dependent appearance cannot match. A shader feature is not a prerequisite for installing the supported maps.
- [ ] Copy the source emissive RGB, strength and associated ARH alpha together where those channels are bound. The observed delta is new azurite `(0.05, 0.20, 0.65) × 0.5`, clear quartz `(0.65, 0.75, 0.85) × 0.25`, uranium `(0.10, 0.65, 0.18) × 0.8`, water `(0.02, 0.38, 0.45) × 0.35`, and crystal strength `0.6 → 0`. Keep the source settings for already-emitting materials and check their new masks. For uranium, enable the authored emission **without** changing the selected DDS files. Verify a nonzero mask on intended emissive texels; disabling crystal must leave it with zero authored emission even if a neutral mask is present.
- [ ] Qualify clear quartz, crystal, and water explicitly. Positive emissive RGB/strength participates in the branch's receive-only/source decisions (`App.Renderer.GridPass.cpp` and `world_lighting_projection.slang`); binding a source map or copying four TOML floats cannot certify optics. With the fixed Lab held identical, use production-material captures to verify the intended scene illumination, foreground reveal, and blend/depth at 1× and 4×. If direct water or quartz emission conflicts with the optical contract, present a measured choice between a distinct authored emitter and a separately scoped renderer change. Do not silently drop either emitter or waive the gate.
- [ ] Produce a paired 67-material view from the **registered** source and candidate DDS, using identical order, scale, and lighting controls. Compare decoded maps, descriptor scalars, and lit crops as separate checks; use the same presentation model for the common-role A/B and label the unported MAT behavior separately. Compare source scene captures to equivalent Frontier/Showcase crops, and capture a controlled receiver beside the new emitters with the emission enabled and disabled. A source-frame mismatch must be either a named limitation of the 128-byte path or a corrected asset, never a hidden subset.
- [ ] Run pre-publication format/reference checks, the four profile validators, explicit-ID and fixed Lab tests, both saved-camera replays, and native Vulkan 1×/4× coverage and reveal tests. Run seeded generation and checkpoint checks if content fingerprints or numeric bindings change. Diagnose the existing pressure-fixture mismatch separately; use a measured generated cohort and verify the late dig still exercises a meaningful reproduction before changing its expected count. Keep Windows/D3D12 runtime status explicit.

## Task 3 — Consolidate Material Maker scripting inside Texture Forge

**Files:** `tools/texture-forge/{forge/material_maker/,material-maker/patches/,README.md}`, `art/materials/material-maker/{sources.lock.json,recipes/,LICENSES/}`, `tools/texture-forge/forge/{cli.py,catalogue.py,cook/,qa/,publish/}`, `tools/texture-forge/tests/{test_import_maps.py,test_encode.py,test_publish.py,test_gates.py,test_docs.py}`.

- [ ] Implement `forge export-material-maker --lock PATH --recipes DIR --source-archive DIR --out DIR [--recipe KEY ...]`. Fold the needed behavior from `tools/material-maker/run_export.py`, `kb/tools/export_community_set.py`, and `kb/tools/import_community_maps.py` into Forge's adapter and recipe modules. Keep one CLI runner, one normalization path, and one pinned exporter environment. Catalogue harvesting and retries are opt-in authoring tools if still needed; the release export reads sealed inputs. Replace `pack_placeholders.py` with the existing Forge cooker and converge source checks, preview, and provenance into Forge QA. Retire the duplicate Python entry points after output parity; do not make a procedural fallback reachable from the new command.
- [ ] Require `export.json` and normalized lossless maps: export graph and raw graph digests, Material Maker and patch identities, per-map digest and origin (`graph`, `derived`, `neutral`, `authored`), plus the recipe/seed/transform that produced it. Declare spatial versus unmasked emission in the recipe so `forge build` cannot silently lose an emitter through an omitted `--mask-stem`. Optional channels are resolved by a named recipe; missing required files, hash drift, conflicting identities, or unsupported dimensions fail before cooking starts. Test the adapter against a small sealed fixture independent of Material Maker installation; validate a fresh exporter run against real community, emissive, shared/seeded, flat-glass, and non-CC0 licensed witnesses.
- [ ] Implement `forge build --pack-root PATH --exports DIR --out DIR [--material KEY ...]` as orchestration over the existing import/pack/cook/validate pipeline. Reuse its candidate approval, exception, and recovery machinery; never invoke `generate`, diffusion, or a filename fallback in this route. `build` exposes its exact selection, dimensions, consumed planes, build fingerprints and approval (`qa.json`). Test one valid full fixture and failures for incomplete/extra records, wrong channel role/color space/size, stale exports, unsupported format, and changed candidate after approval. Keep the existing precise command for a targeted tool diagnosis.
- [ ] Publish the migration's explicitly reviewed descriptor overlay, texture changes, installed receipt, and removals as one candidate. Extend the existing approval/transaction allowlist only for registered material and World TOMLs in those directories and the installed receipt when they are part of the validated closure. Ordinary export builds do not generate or edit world/material TOMLs. Test rejection of unrelated overlay paths and interrupted publication before and after the descriptor changes. Stage the build only after the transaction finishes.
- [ ] Preserve the migration's byte-identical adoption receipts. For later re-cooks, measure decoded quality against the pinned **lossless export**, not against previously compressed DDS. Record the native encoder/mip implementation identity and its settings. On the same pinned host and tools, run two independent scratch cooks and compare each DDS and manifest's stable inputs. Across toolchain versions, require valid mip/role contracts and measured image differences instead of assuming byte identity. Keep source art acceptance and runtime optics acceptance separate from candidate compression thresholds; any waived numeric gate is hash-scoped with its measured result and explicit sign-off.
- [ ] Verify safe interruption and retry using the existing publish/recover tests. Include preview-versus-publish binding identity, missing provenance, files outside the candidate, case collisions, and renamed-file failure paths. Reuse one approval format and make partial release approval impossible. Test that legacy `generate`/`all` cannot overwrite Material Maker entries and that Stylized's supported workflows still execute.

## Task 4 — Tidy the tree and retire competing entry points

**Files:** `assets/worldgen/default/pack.toml`, `assets/worldgen/default/textures/{materials,fixtures,backgrounds}/`; `tools/texture-forge/forge/{catalogue.py,cli.py,cook/encode.py,qa/report.py}`; preview currently at `tools/texture-forge/qa_preview.py`; `cmake/StageWorldgen.cmake`; `tools/texture-forge/{README.md,docs/OPERATIONS.md}` and callers/tests found in the repository.

- [ ] Make pack-relative path the single payload identity from the catalogue through import, encode, QA, receipts, publication, preview, and staging. The present `TextureBinding.source_path` serves the preview, but `cook/encode.py` and `qa/report.py` still reconstruct `textures/<basename>`. Replace those assumptions together; use stems for user selection only. Test two distinct directories with the same basename, path traversal/symlinks, case-fold collisions, shared byte-identical maps, and a moved binding across a staged install.
- [ ] Move Default descriptors and DDS into `textures/materials`, `textures/fixtures`, and `textures/backgrounds`, updating manifest paths and texture `source` paths in one transaction. Keep asset registration keys and numeric IDs; prove all moved payload hashes match and that the deployment deletes old paths. Preserve required license/provenance material in distribution and leave exports, archives, caches and evidence out. Verify whether presentation fingerprints change under path moves and record it; never relax checkpoint identity checks.
- [ ] Implement `forge audit --pack-root PATH --lock PATH --out DIR [--source-archive DIR]`. Inspect actual installed role bindings, dimensions and full mip lengths, license/graph records, installed hashes and distinct source-versus-adapted receipts. With the source archive, recompute graph and map hashes and verify decoded DDS against source and exception receipts. Generate one fresh installed-DDS HTML and machine report keyed to this exact pack. Check all 67 rows and deliberate exceptions; return nonzero on any missing or unexpected release item or hash. Provide the one-command release audit in `tools/texture-forge/README.md`. Move the preview implementation under Forge QA and use it in the audit; migrate all live callers or keep its entry point only if it has an independent supported workflow.
- [ ] Remove duplicate active `kb`-style verifiers, publication wrappers, and obsolete Forge instructions from the destination workflow after the replacement is exercised. Preserve historical artifacts by reference or in the sealed archive. Keep the Material Maker exporter independent of the game's build and the Forge cook independent of graph editing. Run docs command checks and confirm a clean game-only build stages the Default and Stylized packs without Python art tooling.

## Task 5 — Re-author the rest of the game texture inventory

**Files:** `art/materials/material-maker/recipes/`, `assets/worldgen/{default,stylized}/`, consumed payloads under `assets/textures` and `assets/meshes`, and existing texture/mesh staging and validation tests.

- [ ] Review and select community graph recipes by consumer cohort: the remaining Default materials, background layers, and shipped Showcase/Lab artwork; the Stylized pack; and shared/mesh surface images reached by the game. Preserve recognizable materials and the visual distinction between packs, background parallax/fog and seam alignment, mesh UVs and atlas layout, alpha cuts, tangent normal convention, and existing binding/phase semantics. A graph may be shared if its recipe and intended use are explicit. Source selection can use CC0, attribution, share-alike, or other terms with suitable authorization; unresolved rights are a named blocker for the relevant image.
- [ ] Convert Stylized from its actual legacy PNG descriptors to the supported role-aware cook as a coherent pack change. Preserve numeric IDs and world behavior; validate each of its three registered profiles directly if the current CTest list lacks entries. Reconcile bound, source-only, and orphan PNGs; remove a legacy payload only after all of its consumers have moved. For shared/embedded mesh textures, use Forge export/import and the existing consumer's supported encoding. Use DDS where the loader supports it; preserve supported embedded/atlas encoding until an equivalent validated DDS binding exists. Do not change mesh UVs, add decoder support, or rename an atlas on the assumption that a file extension is sufficient.
- [ ] Require an installed-runtime comparison per cohort, not a filename count. Resolve and recapture the full inventory with source/recipe/license, final hash, actual loader path, and approval. Repeated materials, alpha edge cases, backgrounds at composition scale, and secondary mesh roles each get a rendered witness. Entries still using legacy art, including any game-visible fixture that did not qualify, remain open until migrated or explicitly accepted as exceptions. The test control can retain baseline bytes without serving as an excuse to leave game-visible art unreviewed.

## Release order and exit criteria

1. **Evidence and staged visual migration:** Task 1, then Task 2 in a scratch pack. Review the content and optics before publishing any replacements.
2. **Authoring pipeline and tree cleanup:** Tasks 3–4 in independently reviewable changes. Reuse staged art evidence only when payload, binding, appearance, and capture conditions still match.
3. **Migrate other consumers:** Task 5 by reviewed cohort. Publish each coherent closure atomically to the appropriate pack or asset tree. In parallel, qualify worldgen against the [worldgen plan](2026-12-09-worldgen-scale-and-variety.md), initially holding art constant.
4. **Final candidate:** Rerun the installed audit, `pytest` for Forge with the native encoder/measurer configured, native mip tests, every shipped profile validator, and the affected mesh/render, fixed Lab, checkpoint, and worldgen regressions. Capture both saved cameras and representative playable worlds with the final textures and one proven new light source. Compare post-publication hashes to the approved sources and candidates.

The release is complete when the side-by-side report accounts for **all 67** reference materials and a runtime inventory accounts for **all consumed authored game textures**; the intended lights and visual witnesses pass; and a clean checkout can verify or re-cook from the pinned export without using the other worktree. The worldgen review must pass separately before calling the combined art and world update complete. Record intentional exceptions, failed gates, and unrun platform checks with their exact scope.
