# Retake pipeline audit

Read-only audit by GPT-6.2 Sol, followed by cleanup in this checkout.

## Pack state

- **Canonical pack:** `assets/worldgen/default` was current. All 264 material
  DDS matched their manifests and decoded source maps.
- **Build deployments:** `out/build/clang-rel/game/worldgen/default`,
  `out/build/clang-dev/game/worldgen/default` and
  `cmake-build-debug/game/worldgen/default` were stale. They are now restaged
  from the canonical pack.
- **Separate stylized pack:** `assets/worldgen/stylized` is not the same pack
  (242 DDS, different bindings). It was not overwritten.
- **Experiment copies:** `/tmp/opencode/water-rim.*` content deployments are
  stale and were not touched.

## Root causes

1. **Legacy authored fallbacks contaminated community blends.**
   `force_fallback` cleared a channel, then loaded `kb/generated/<id>` before
   deriving anything. The rejected authored retake maps were still there, so
   all 18 authored-era retakes received old authored normal/AO maps over new
   community albedo/height. This was the main non-matching-channel bug.
2. **Per-channel donors had unrelated feature scales.** Independent albedo,
   height, normal, roughness and mask donors were blended as if their features
   aligned. Some roughness donors were from a different surface than the height.
3. **Optics had competing sources of truth.** Several gem descriptors enabled
   emission while the maps were black; aluminum/iron ore inherited metallic
   descriptor values; polluted ice retained unrelated transmission.
4. **Gates checked files, not relationships.** Each channel passed its own
   range/tiling test while normal-vs-height, AO-vs-height and DDS-vs-source
   agreement were unchecked.
5. **Freshness checks could certify cached or mixed inputs.** Export skip logic
   and per-file packing did not prove the whole material set came from one run.

## Cleanup applied

- Archived the rejected authored retake map sets to
  `kb/archive/authored-retake/`; they are no longer import fallbacks.
- Added a legacy fallback allow-list in `import_community_maps.py`. Only the
  original launch materials can use `kb/generated` fallbacks; all retakes derive
  missing channels from their final community maps.
- Rewrote the 20 recipes around **one structure owner per region**, with
  colour-only donors or a complementary crystal/host mask. Normal and AO are
  derived from the final height.
- Fixed emission/metallic descriptors: autunite, diamond, emerald, fluorite and
  ruby no longer emit; aluminum is nonmetallic bauxite; iron ore is a
  low-metallic oxide rock.
- Added `skill/gates/check_coherence.py`: albedo/height structure, normal/height
  direction, AO/height model, per-channel seams and DDS/source agreement.
- Added `kb/tools/verify_pack.py`: decodes installed DDS and compares
  colour/ARH/MAT planes and normals against the current source maps.
- Replaced the gneiss `1954` albedo (0.327 wrap jump) with the tile-safe `371`
  layered source.

## Verification

- 66/66 material gates pass.
- Pack verification: **66/66** installed DDS match the current source maps.
- Coherence hard checks pass for all 20 retakes; normal direction 0.91–0.99 and
  AO/height model 0.99–1.00.
- Three worlds validate.
- `--worldgen-acceptance` PASS (372 texture entries).
- QA previews and game captures regenerated.

## Remaining notes

- **60 unique primary sources + 6 controlled derivatives:** calcite/fluorite
  (`1538`), gneiss/iron_ore (`371`), clear quartz/diamond (`409`),
  uranium/emerald (`998`), ice/polluted ice (`514`), sulfur/ruby (`1106`).
  These are deliberate complementary structures, not accidental repeats.
- Medium-confidence reads remain `diamond` (no rough-octahedra CC0 source),
  `salt` (no hopper source), `fluorite`, `diamond` and `iron_ore`; all are
  natural and channel-coherent now.
- The `stylized` pack and transient experiment deployments remain separate; the
  canonical `default` pack and the staged build deployments are current.

## Second 8-material retake

The owner's named community pool was re-audited for autunite, crystal, diamond,
emerald, pebbles, magma, laterite and gneiss.

| Target | Installed community recipe |
|---|---|
| `autunite` | `1106` sulfur-crystal structure + `1215` rock host, lemon-olive grade |
| `crystal` | `131` violet facet structure + `1215` host |
| `diamond` | `1215` host + `983` pale pyrite-facet structure (best available proxy) |
| `emerald` | `998` green prism structure + `497` host |
| `pebbles` | `478` direct control |
| `magma` | `738 Floating magma rocks` structure + hot mask |
| `laterite` | `615 Stylized Dirt` structure, red laterite grade |
| `gneiss` | `1215` banded structure + `1181` colour modulation |

Named-pool outcomes: `1105 Fossilified sandstone`, `201/575 Stylized Moss`,
`837 Gorgeous Garden`, `738 Floating magma rocks` and `403 Desert cliff` now
export; `1226 Stylized Ice Formation` still fails. `403` was rejected as a
laterite structure because AO/height/roughness do not tile; its albedo also
introduced a visible horizontal seam at 30%, so laterite uses `615` alone.
`1976 Painterly cliff`, `932 Stylized Carved Stone`, `81 Desert cliff rock`,
`806/908 Stylized Sandstone`, `1228 Stylized Sand` and `1807 Simple Stylized
Sand` are CC-BY and were not shipped.

The saved QA preview now samples the height channel once and applies a bounded
UV bump offset, then samples colour/normal/AO/roughness/emission/MAT at that
offset. ARH/MAT fallback loading gives height to particle materials that lack a
surface binding (pebbles, magma).

Final state: 66 CC0 community-derived sets, 58 unique primaries plus eight
controlled repeat uses across six sources, 66/66 gates, 66/66 pack verification,
three worlds validate and acceptance passes with 376 texture entries.
