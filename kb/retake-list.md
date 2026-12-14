# Natural-material retake list

**Status:** applied. Report: `kb/retake-review.md`. All 20 original targets use
community samples. Round 2 replaced five owner-flagged sets and added
`magma_rock`; round 3 re-sourced three sets the owner rejected again; round 4
replaced seven materials with owner-named samples (three CC0, three CC-BY, one
CC-BY-SA, all credited). All 67 installed sets pass gates, four worlds validate
and `--worldgen-acceptance` passes (376 texture entries).

All 20 targets are natural materials in their natural state. Shipped maps must
not contain man-made elements: no bricks, tiles, mortar, plaster, concrete,
planks, panels, pipes, machinery, coins, signage, text, architecture, food or
decorative props.

> The table below records the **pre-retake** source state. The installed
> community-blend recipes are in [Applied result](#applied-result).

| # | PPR id | current source | current source title | why it is being retaken |
|---|---|---|---|---|
| 1 | `anhydrite` | `1112` | Bunker concrete | reads as man-made concrete |
| 2 | `calcite` | `1934` | Genshin Impact_Marble Tile_01 | man-made marble tile |
| 3 | `gypsum` | `951` | Stylized Plaster Wall | man-made plaster wall |
| 4 | `breccia` | `969` | Constuction debris | construction rubble, not natural breccia |
| 5 | `gneiss` | `1115` | Stylized trench wall | wood/trench banding, not folded gneiss |
| 6 | `tuff` | `828` | Barnacles | barnacle/industrial look, not volcanic tuff |
| 7 | `aluminum` | `1113` | Junky panels | scrap panels, not a natural aluminium mineral |
| 8 | `copper` | `872` | Pirate money | coins, not native copper |
| 9 | `iron_ore` | `118` | Rusted Space Metal Panels | space panels, not iron ore |
| 10 | `wolframite` | `126` | Black Alien Metal | alien metal, not tungsten ore |
| 11 | `autunite` | `1187` | Crystal Moss | moss/crystal mix, not yellow-green uranium mica |
| 12 | `rust` | `1108` | Weathered metal plates | plate seams, not a natural oxide crust |
| 13 | `diamond` | `426` | Ancient pedestal | concentric pedestal, not a natural diamond/gem |
| 14 | `emerald` | `1664` | Jade | jade, not emerald crystal |
| 15 | `fluorite` | `419` | Rosette - Mayterials22 | decorative rosette, not fluorite crystal |
| 16 | `ruby` | `1654` | Diamond | diamond recoloured red, not natural ruby |
| 17 | `salt` | `1119` | Crystalline Scree | cubic blocks, not hopper salt |
| 18 | `pebbles` | `405` | Beach - Mayterials2022 | beach sand/props, not a pebble aggregate |
| 19 | `magma` | `165` | Stylized Lava Ground | review concept; lava ground is acceptable but may be too flat |
| 20 | `polluted_ice` | `2008` | Cracked Clay | cracked clay tinted blue, not ice with inclusions |

## Evidence map

- Current 67-set contact sheet: `kb/evidence/mm-port-contact.png`.
- Per-material lit close-ups: `kb/community-generated/<id>/gates/contact_sheet.png`.
- Interactive/channel QA: `kb/evidence/qa-preview.html`,
  `kb/evidence/qa-preview.png`, `kb/evidence/qa-preview-channels.png`.
- Mapping and adjustments: `kb/community-map.json`.
- Installed records and licenses: `kb/community-generated/manifest.json`,
  `kb/community-generated/credits.md`.
- Community catalog: `kb/raw/catalog.json` (1880 records; mixed licenses).
- Sample previews: `kb/raw/previews/<source_id>.webp`.
- Parsed channel coverage: `kb/parsed/<source_id>.json`.
- Source graphs (read-only reference): `kb/raw/ptex/<source_id>.ptex`.
- Export failures/replacements: `kb/problems.md`.
- Weak-material report: `kb/final-report.md`.

## Review deliverable

The review lane must return, for every target:

1. What the current result/source reads as and precisely why it is wrong.
2. The best CC0 primary sample (id/title) with preview/channel evidence.
3. An optional CC0 secondary blend and channel weights.
4. A concrete art direction: real-world reference, palette, macro/micro scale,
   relief/roughness, and what to avoid.
5. Confidence and any target where the CC0 library has no credible natural
   sample.

No source may be shipped if it is CC-BY-SA or unlicensed. Do not choose a
sample on name alone; verify the preview and parsed channels.

## Apply plan after review

1. Update `kb/community-map.json` with the accepted sources/blends and distinct
   seeds.
2. Export only the changed sources through
   `python3 kb/tools/export_community_set.py --only <ids> --force`.
3. Re-import the full 67 map, gate all 67, pack 268 DDS, regenerate QA previews
   and game captures, and rerun world validation/acceptance.


## Applied result

All 20 are installed as community sample composites. The final coherent recipes
use one structure owner per region; albedo-only donors are colour-only.

| Target | Structure / colour recipe |
|---|---|
| `anhydrite` | `477` structure, cool grade |
| `calcite` | `1538` structure + `177` albedo clouding |
| `gypsum` | `288` structure + `177` albedo; roughness derived from height |
| `breccia` | `1096` structure alone |
| `gneiss` | `1215` banded structure + `1181` colour modulation |
| `tuff` | `517` structure alone, ash grade |
| `aluminum` | `474` bauxite structure alone, nonmetallic |
| `copper` | `228` host + `983` seam structure + `765` seam colour |
| `iron_ore` | `371` structure + `1241` oxide colour only |
| `wolframite` | `498` blade structure + `177` quartz colour only |
| `autunite` | `1106` crystal structure + `1215` host, lemon-olive grade |
| `rust` | `1241` structure/roughness + `769` albedo variation only |
| `diamond` | `1215` host + `983` pale facet structure |
| `emerald` | `998` prism structure + `497` rock host |
| `fluorite` | `1538` host + `131` crystal structure + `998` tint |
| `ruby` | `1106` crystal structure + `177` marble colour only |
| `salt` | `1119` structure alone |
| `pebbles` | `478` direct control |
| `crystal` | `131` violet facet structure + `1215` host |
| `laterite` | `615` earth structure, red laterite grade |
| `magma` | `738` floating magma-rock structure |
| `polluted_ice` | `514` ice structure + `2007` sediment colour in low recesses |

Later rounds superseded the `autunite`, `crystal`, `diamond`, `emerald`, `pebbles`
and `ruby` rows above; see the round-2 and round-3 sections.

## Round 2 — owner-flagged retakes and the magma_rock element

The owner flagged five installed sets as too geometric, channel-incoherent or
conceptually wrong (autunite, crystal, diamond, emerald, pebbles), plus a redder
ruby and a new `magma_rock` element that must spawn along magma. All recipes
prefer a single source over masked blends (no wide fade bands); each candidate
was auditioned through four rounds before selection.

| Target | Final recipe |
|---|---|
| `autunite` | `1106` crystal structure + `1215` hard-edge host mask (0.48–0.52, inverted), lemon-green grade |
| `crystal` | `131` violet facet structure alone |
| `diamond` | `1119` ice structure alone, icy cyan grade |
| `emerald` | `1187` emerald-green structure alone |
| `pebbles` | `478` pebble structure + `615` dirt gap-fill layer (mask height 0–0.42) |
| `ruby` | existing recipe, recoloured to `[0.86, 1.3, 0.88]` for a true red gem |
| `magma_rock` | `1103` magma-rock structure (used a second time, with `obsidian`); new element/material/pack registration; rim-painted inside the `magma_vault` feature so it spawns along magma |

Evidence: `kb/evidence/mm-retake5-contact.png` (six retakes + controls), gates
67/67, pack verification 67/67, acceptance 378 texture entries.

## Round 3 — crystal, emerald and pebbles re-sourced

The owner rejected the installed `crystal`, `emerald` and `pebbles` as "ugly and
completely wrong" and asked for completely different CC0 samples from the
stylized pool. Candidate graphs were exported in batches, imported as graded
trials through the full gate set, and audited by an independent art director
before selection. All three ship as single sources with no fade blend.

| Target | Final recipe |
|---|---|
| `crystal` | `1122` Gloom Field alone: blue-violet amethyst `gem_albedo` `[0.44, 0.26, 0.80]` with `gem_contrast` 0.55 tendril knockback; source normal at `normal_scale` 0.40; emissive disabled (`emissive_strength` 0.0) |
| `emerald` | `918` Stylized Rock alone: dark teal-beryl grade `[-0.245, 1.87, 0.72]`; height derived from albedo |
| `pebbles` | `1730` Bloody pebbles alone: ochre-desat grade `[0.10, 0.32, 0.86]` (no blood read); `normal_scale` 1.25 for inter-pebble relief |

Audition notes: `867` and `1226` bake flat parallax stacks and were rejected.
Sources tried and rejected: `1541`, `1651`, `1645` (sparse dot scatter or
undersampled), `425` and `1187` (rectilinear grid substrate), `828`, `1704`,
`183`, `604`, `863`, `490`, `545`, `744`, `617`.

Evidence: `kb/evidence/mm-retake3-contact.png` (lit plane/sphere sheet),
gates 67/67, coherence 21 rows with zero violations, pack verification 67/67,
acceptance 378 texture entries.

## Round 4 — owner-named source replacements

The owner named six further samples plus a replacement crystal. Each material
now uses its named graph alone (no host blend); the owner approved the
non-CC0 licenses with attribution. Variants were auditioned and audited before
install.

| Target | Final recipe |
|---|---|
| `crystal` | `131` Purple Crystals alone: amethyst grade `[0, ×1.15, ×1.30]`; `normal_scale` back to 0.65 for the faceted shard normal; emissive stays disabled |
| `sand` | `1522` Stylized Sand alone, raw warm tan ripples |
| `anhydrite` | `783` ground HxH style alone: pale neutral `[0, ×0.45, ×1.50]`; flat source roughness derived from height |
| `regolith` | `278` Moon alone: small brightness lift `[0, ×1.0, ×1.12]`; dark grey cratered soil |
| `chalk` | `1954` Layered Rock alone: near-white `[0, ×0.30, ×1.45]`; fine laminae read as faint bedding ghosts; `normal_scale` 0.7 |
| `dolomite` | `1416` Dolomite Rock alone: pale buff `[0, ×0.85, ×1.15]`; height/AO derived from albedo |
| `conglomerate` | `720` layered cliff side alone: mildly neutral `[0, ×0.85, ×1.10]`; irregular wavy beds, no running bond |

Source notes: `278` exports as EXR only and was converted to PNG before import;
`783` ships a flat roughness map; `131` is also a donor inside `fluorite`, and
`1522` is also `snow`'s source (heavily white-lifted), so both are controlled
repeat uses rather than new twins.

Licenses: `131`/`1522`/`1954` are CC0; `783`/`1416`/`720` are CC-BY and `278`
is CC-BY-SA. All are credited in `kb/evidence/mm-port-credits.md`; the
share-alike obligation applies to the `regolith` texture only.

Evidence: `kb/evidence/mm-replace4-contact.png`, gates 67/67, coherence 21 rows
with zero violations, pack verification 67/67, acceptance 376 texture entries
(two fewer than round 3 because `sand` and `snow` now share `1522`'s normal map
and the bindless cache dedupes identical content).

The pack is **67 community-derived sets**: 58 unique primaries plus nine
controlled repeat uses across eight sources (autunite/ruby/sulfur `1106`,
basalt/gneiss `1215`, calcite/fluorite `1538`, diamond/salt `1119`,
dirt/laterite `615`, ice/polluted ice `514`, obsidian/magma_rock `1103`,
sand/snow `1522`). 59 used sources are CC0, three are CC-BY and one is
CC-BY-SA. No authored/procedural maps remain.
`kb/evidence/mm-retake-contact.png` is the 20-material sheet;
`kb/evidence/mm-retake8-contact.png` is the second 8-material retake;
`kb/evidence/mm-retake5-contact.png` is the round-2 sheet;
`kb/evidence/mm-retake3-contact.png` is the round-3 sheet;
`kb/evidence/mm-replace4-contact.png` is the round-4 sheet;
`kb/retake-pipeline-audit.md` records the cleanup.
