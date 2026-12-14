# Final report — Material Maker technique KB and full 67-material natural port

This report records the historical four-map export. Its [manifest](evidence/materials.manifest.json)
belongs to that export. The current [Default pack](../assets/worldgen/default/PROVENANCE.md)
uses Forge's installed bindings. Run `tools/texture-forge/.venv/bin/python kb/tools/verify_provenance.py`
to check those bindings, or pass `--reference-pack PATH` to check a historical
export containing the original `textures/` directory. Run the legacy packing
commands below only in a disposable copy of the historical source tree.

The checkout keeps the graph selection from `art/materials/material-maker/sources.lock.json`,
its previews, and the recipes and summary reports. The full catalog download,
intermediate `kb/parsed/` records and `kb/raw/node_defs/` are local research
caches. Use `kb/tools/harvest_materials.py`, `fetch_node_defs.py` and
`analyze_ptex.py` in a scratch copy for a fresh survey; upstream content may
differ from this report. For new selections, explicitly add the raw and
export graphs and preview with `git add -f` alongside the updated lock.

## Status against the definition of done

| Requirement | Status | Evidence |
|---|---|---|
| `kb/needs.md` and `kb/conventions.md` exist | **Done** | 67-material target; 256²/4 m/BC7/BC5/ARH/MAT contract |
| 25+ technique cards, most validated | **Done** | 34 cards; 25 `validated: true`; 9 intentionally false |
| Generation skill and gates run | **Done** | `skill/SKILL.md`; 4 gate scripts; 67/67 materials pass |
| Every needs material exported under the game asset path | **Done** | 67 materials × 4 DDS = 268 files; `assets/worldgen/default/textures/` |
| Materials display in the game | **Verified** | 4 worlds validate; GPU previews; `--worldgen-acceptance` PASS (376 texture entries) |
| Final report lists weak materials | **Done** | This report, section “Weak materials” |

## What was built

### Knowledge base

- **277** stylized-tag `.ptex` graphs harvested from Material Maker’s community
  library, with previews and metadata (`kb/raw/`, `kb/manifest.json`,
  `kb/raw/catalog.json`). **275/277** parsed; `381` and `385` are recorded
  failures.
- **399** Material Maker node definitions downloaded and used to verify every
  node type (`kb/raw/node_defs/`).
- Format document (`kb/ptex-format.md`), node vocabulary (`kb/nodes.md`),
  structural statistics (`kb/stats.md`), and 275 parsed records
  (`kb/parsed/`).
- **34 technique cards** (`kb/cards/`), 25 validated against generated materials.
- **67-material full port** of the 91-material pack, covering sediment,
  igneous/metamorphic, ore/metal, crystal/translucent, organic, fluid, particle
  and built surfaces.

### Materials

- **Full port:** 67 map sets in `kb/community-generated/<id>/`, all from
  **community graphs**: **58 unique primaries + 9 controlled repeat uses**
  (`magma_rock` shares `1103` with `obsidian`; `diamond` shares `409` with
  `clear_quartz`; `polluted_ice` shares `514` with `ice`). Maps are albedo,
  normal, roughness, height, AO, metallic, emissive, transmittance and
  absorption, plus the source graph, source preview, material record, contact
  sheet and gates.
- **Sample blends, not synthesis.** Twenty natural retakes combine a primary
  sample with one or two donor samples by channel weights or spatial masks
  (crystal height, vein height, emission, luminance). Eight older secondary
  sources continue to supply blend detail for chalk, slime, salt, ice, pumice,
  obsidian, rust, algae, magma and water.
- The previous local-renderer sets remain in `kb/generated/<id>/` as fallback
  provenance.
- Eleven materials were reworked from new CC0 sources: chalk, pumice, obsidian,
  rust, crystal, salt, water, algae, slime, ice and magma. Chalk adds a sand
  height blend plus deterministic grain; obsidian is lifted for glassy
  structure.
- **Twenty natural-material retakes** removed man-made shape language using
  community samples only: `pebbles` → `478 Pebbles`, `magma` → `444 Stylized
  flowing lava`, layered/banded rock blends for anhydrite, calcite, gypsum,
  breccia, gneiss, tuff, aluminum, iron_ore, salt and rust, and masked mineral
  composites for copper, wolframite, autunite, diamond, emerald, fluorite, ruby
  and polluted ice. See `kb/retake-list.md`, `kb/retake-review.md` and
  `kb/evidence/mm-retake-contact.png`.
- Selection and per-material source/color adjustments: `kb/community-map.json`.
  Credits: `kb/community-generated/credits.md` and
  `kb/evidence/mm-port-credits.md`.
- Installed swap-contract DDS: **268** files
  (`<id>.dds` BC7 sRGB, `<id>_normal.dds` BC5 octahedral,
  `arh_<id>.dds` linear BC7 AO/rough/height/emissive,
  `mat_<id>.dds` linear BC7 metal/aniso/transmit/absorb).
- Manifests:
  - `assets/worldgen/default/materials.manifest.json`
  - `assets/materials.manifest`
- The packer saves previous textures locally in `kb/backup-textures/`.
  These rollback copies and the harvest's `kb/raw/pages/` HTML snapshots
  are excluded from Git. The source graphs and manifest remain tracked.

### Skill and gates

- `skill/SKILL.md` — brief → cards → height-first graph → render → contact
  sheet → gates → Forge packing → iteration.
- `skill/gates/check_tiling.py`, `check_channels.py`, `contact_sheet.py`,
  `common.py`, `run_gates.py`.

## Evidence

### Gates

- `run_gates.py` on Tan Sandstone: PASS (5/5 maps tiling; channels pass).
- `run_gates.py` on all 67 community-derived materials: **67/67 PASS**.
  `glass` and the seven cloud/gas sets are intentionally run with
  `--allow-flat` where a smooth or uniform surface is the intended result.
- Gate reports and contact sheets are persisted in
  `kb/community-generated/<id>/gates/`; the montage is
  `kb/evidence/mm-port-contact.png` (67 sets).

### DDS

- 268/268 files parse as canonical Forge DX10 DDS, 256², 9 mips, correct DXGI.
- Normal: BC5 octahedral edge p99 **1.91°**; mean absolute normal error
  ~2.0e-5. No green flip.
- ARH channel correlation on community sandstone: AO **0.996**, roughness
  **0.995**, height **0.999**.
- Crystal ARH alpha keeps the legacy authored emissive mask, but the amethyst
  descriptor sets `emissive_strength = 0.0`, so it never contributes light.
- Provenance chain: **PASS** via `kb/tools/verify_provenance.py` (sources,
  licenses, graph copies, DDS layout, manifest hashes); evidence list in
  `kb/evidence/pipeline-evidence.md`, recorded output in
  `kb/evidence/pipeline-provenance.txt`.
- Copper MAT metallic vs source: corr **0.9999**.
- Forge measurement at 256²: colour mean error ~1.6e-4, edge p99 0.0149;
  ARH roughness p99 0.0305.

### Game

- `--validate-worldgen`:
  - frontier: rc 0, 228 textures;
  - hollows: rc 0, 228 textures;
  - lighting_showcase: rc 0, 238 textures;
  - lighting_lab: rc 0, 232 textures.
- `--worldgen-preview --worldgen-gpu-output`: produced `start`, `seam`,
  `surface`, `texture` captures for frontier and lighting showcase. The captures
  show the installed masonry/brick, lava/magma, algae and dark-rock materials on
  real terrain. The preview process aborts at shutdown after writing the
  captures (recorded in `kb/problems.md`).
- `--capture-frame`: interactive frames captured successfully.
- `--worldgen-acceptance`: **rc 0**, phases 1–5 completed (camera, seam edit,
  previews, two New Games); peak texture entries **376**.
- Persisted captures: `kb/evidence/game-frontier-start.png`,
  `game-frontier-surface.png`, `game-frontier-texture.png`,
  `game-showcase-start.png`, `game-showcase-surface.png`,
  `game-showcase-texture.png`, regenerated against the final retake pack. Log
  excerpts in `kb/evidence/game-acceptance.txt`.
- Retake sheets: `kb/evidence/mm-retake-contact.png` (first 20),
  `mm-retake5-contact.png` (round 2), `mm-retake3-contact.png` (round 3),
  `mm-replace4-contact.png` (round 4, owner-named sources).
- QA preview: `kb/evidence/qa-preview.html` (interactive, DDS-decoded),
  `qa-preview.png` (67-card overview), `qa-preview-channels.png` (67×8 channel
  matrix), `mm-port-contact.png` and `mm-rework-contact.png`. Legend in
  `kb/evidence/qa-preview.md`.
- Channel coherence (`skill/gates/check_coherence.py`) over the 21 audited
  materials: zero violations; AO advisories on community sources reflect baked
  graph AO. Results in `kb/evidence/channel-coherence.{json,md}`.

## Weak materials

| material | why it is weak | suggested next step |
|---|---|---|
| `water` | Still uses `487`; the better CC0 ocean graphs (`1197`, `667`) were too heavy or had no usable PBR output. | Export `1197` on a faster runtime or build a dedicated water graph. |
| `granite` | The selected stone source is blocky; it lacks the speckled feldspar/quartz/mica mosaic. | Use a finer interlocking-granite source or add a speckle pass. |
| `glass` | Uses the flat fallback pane; the CC0 leaded-glass sample was unsuitable for a clear PPR pane. | Keep the flat pane and add edge/trim geometry, or find a clean glass source. |
| `obsidian` | The source is dark volcanic rock; the albedo is lifted and the conchoidal scars are visible, but it remains very dark. | Use a glassy fracture source with sharper rim highlights. |
| `chalk` | The `1954` Layered Rock source carries stronger laminae than the "faint bedding ghosts" brief; the near-white grade and `normal_scale` 0.7 keep it close, but relief is still firmer than chalk. | Find a softer chalk lead, or flatten the height further under game lighting. |
| `salt` | Community crystalline scree is natural but not a true hopper-halite source. | Find a CC0 hopper-salt lead; 1119 is the best current proxy. |
| gas/steam sets | The CC0 library has no volumetric gas sources; the maps are cloud remaps of surface graphs. | Keep them abstract, or author dedicated particle noise graphs. |

The stronger materials are sandstone, limestone, shale, basalt, bedrock,
pumice, crystal, ice, dirt, algae, slime, magma, masonry, copper_ore, iron,
sulfur, uranium_ore, ruby, emerald, fluorite, autunite, coal, pebbles and the
three service-bay metal sets. They read as their intended families at tile
scale, although none is final art.

The port has **58 unique primary sources** plus nine controlled repeat uses
across eight sources: autunite/ruby/sulfur (`1106`), basalt/gneiss (`1215`),
calcite/fluorite (`1538`), diamond/salt (`1119`), ice/polluted ice (`514`),
dirt/laterite (`615`), obsidian/magma_rock (`1103`) and sand/snow (`1522`).
Each repeated source uses a different colour, host or inclusion mask. The previous repeat pairs
(`1181` shale/gneiss, `1119` salt/ice, `998` crystal/uranium) are resolved:
shale uses `1181`, basalt/gneiss use `1215`, salt `1119`, ice `514`. Eight
secondary donors add technique detail without defining another material's
primary identity.

## Applied retake and pipeline cleanup

All twenty natural-material retakes are installed and gate-clean, using
community samples only and one structure owner per region:

- **Direct controls:** `pebbles` (`478`), `magma` (`738`).
- **Single-structure rocks:** anhydrite (`477`), breccia (`1096`), gneiss
  (`1215` + `1181` colour), tuff (`517`), aluminum (`474`), salt (`1119`),
  laterite (`615`).
- **Structure + colour-only donors:** calcite (`1538` + `177`), gypsum (`288` +
  `177`), iron_ore (`371` + `1241`), rust (`1241` + `769`), wolframite (`498` +
  `177` quartz colour), fluorite (`1538` host + `131` crystal structure),
  ruby (`1106` crystal structure + `177` colour), polluted_ice (`514` + `2007`
  sediment colour).
- **Masked mineral composites:** copper (`228` host + `983` vein structure +
  `765` colour), autunite (`1106` crystal structure + `1215` host), diamond
  (`1215` host + `983` facet structure), crystal (`131` facet structure +
  `1215` host), emerald (`998` prism structure + `497` host).

Rounds 2–4 superseded several of the rows above: autunite, crystal, diamond,
emerald, pebbles and ruby were retaken again, `magma_rock` was added, and the
owner then named new sources for crystal, sand, anhydrite, regolith, chalk,
dolomite and conglomerate. Current recipes: `crystal` → `131`, `emerald` → `918`,
`pebbles` → `1730`, `sand` → `1522`, `anhydrite` → `783`, `regolith` → `278`,
`chalk` → `1954`, `dolomite` → `1416`, `conglomerate` → `720`; see
`kb/retake-list.md`.

The rejected authored fallback maps were archived to
`kb/archive/authored-retake/` (local only); the importer now permits `kb/generated` fallbacks
only for the original launch materials. Normal/AO are derived from the final
height for every retake; the preview now samples height once for a UV bump
offset. See `kb/retake-pipeline-audit.md` and
`kb/evidence/mm-retake8-contact.png`.

## Material Maker status: installed binary broken, local patched source works

The **installed/native** Material Maker 1.8/1.7 CLI remains unstable on this
host: it segfaults during startup or after writing the displacement map, even
for a one-node `fbm2 -> Material` graph. The full history is in
`kb/problems.md`.

That is no longer the only path. On 2026-12-07 the CLI was made to work on Linux
with a local, patched Material Maker 1.8 source checkout:

- exact pinned Godot **4.7.2.stable.official.ed1daf0bf**;
- the 399 external `.mmg` node definitions linked beside the Godot executable;
- a patch that awaits the worker’s local `RenderingDevice` and joins the
  renderer thread before quitting;
- Xvfb + lavapipe, which avoids the NVIDIA GLX teardown crash.

Evidence:

- `height-first-stack.ptex`: **10/10** consecutive runs, rc 0, five maps each.
- `tan_sandstone.ptex`: rc 0, five maps.
- `white_marble.ptex` and `rock.ptex` (both previously crashed): rc 0; albedo
  only for white marble because that graph only connects albedo, four maps for
  rock.

Files: `tools/material-maker/README.md`, `setup_linux.sh`, `run_export.py`,
`patches/0001-cli-render-thread.patch`, and
`evidence/2026-12-07-cli-gate.md`.

Consequences for this pass:

- The 67 installed map sets are now **community-derived** from Material Maker
  graphs (59 CC0 sources, three CC-BY and one CC-BY-SA), exported at 256² and
  normalized to PPR channels.
- The prior local-renderer sets remain in `kb/generated/` as fallback
  provenance; the importer uses them only for channels a community graph does
  not connect (or, for glass, for the whole flat pane).
- The 25 cards remain the abstract technique reference. They were originally
  validated against the fallback set; the community maps pass the same gates.
- Community `.ptex` files are rendered for the port; they are retained as
  provenance beside each map set, not copied into the engine.
- The swap contract is unchanged, so the maps can be replaced again without
  code changes.

## Provenance and licenses

- Harvest: **277** materials; **211 CC0**, **6 CC-BY-SA**, **60 with no
  license tag**. Full table in `kb/credits.md`.
- 60 untagged materials were used for **reading and statistics only**; no
  geometry, parameters or shader code was copied into shipped assets.
- Cards describe abstract techniques and working ranges. They do not paste
  community graphs or embedded shader code.
- All **67 installed materials** use community graphs: **59 used sources are
  CC0, three are CC-BY (`783`, `1416`, `720`) and one is CC-BY-SA (`278`)**.
  See `kb/community-generated/credits.md`; source graphs are retained next to
  their maps. CC-BY attribution is in the credits table; the share-alike
  obligation covers the `regolith` texture only. Missing channels are derived
  from the blended height/albedo and the material descriptor; the whole glass
  pane uses the local fallback.
- **58 unique primary sources** plus nine controlled repeat uses across eight
  sources (autunite/ruby/sulfur `1106`, basalt/gneiss `1215`, calcite/fluorite
  `1538`, diamond/salt `1119`, dirt/laterite `615`, ice/polluted ice `514`,
  obsidian/magma_rock `1103`, sand/snow `1522`). All blend and mask donors,
  weights and colour grades are declared in `kb/community-map.json`.

## Swap contract

For each material:

- stable id: existing pack stem;
- stable files: `<stem>.dds`, `<stem>_normal.dds`, `arh_<stem>.dds`,
  `mat_<stem>.dds`;
- stable descriptor keys; only `color_rgba` changed to white (particle alpha
  preserved);
- the manifest records `placeholder: true`, source maps, recipe card and file
  hashes;
- replacing any file with a same-named asset of the same layout/colour space
  requires no code changes.

## Reproduce

```bash
# Harvest (already saved)
python3 kb/tools/harvest_materials.py

# Parse and statistics
python3 kb/tools/analyze_ptex.py --quiet

# Cards/index
python3 kb/tools/build_cards.py
python3 kb/tools/build_index.py
python3 kb/tools/update_card_validation.py

# Full port: seed/export community sources, normalize the primary/donor
# blends and masks, then gate and pack. No authored/procedural sets are used.
python3 kb/tools/export_community_set.py --skip-existing
python3 kb/tools/import_community_maps.py
for d in kb/community-generated/*/; do
  stem=$(basename "$d")
  extra=""
  case "$stem" in
    glass|carbon_dioxide|chlorine|hydrogen|natural_gas|oxygen|polluted_oxygen|steam) extra="--allow-flat" ;;
  esac
  python3 skill/gates/run_gates.py --stem "$stem" --maps-dir "$d" --out-dir "$d/gates" $extra
done
python3 kb/tools/pack_placeholders.py \
  --source kb/community-generated \
  --generator "kb/community-map.json + Material Maker 1.8 patched Linux CLI"

# Provenance chain: sources, licenses, graph copies, DDS layout and hashes
python3 kb/tools/verify_provenance.py
python3 kb/tools/verify_pack.py

# QA preview from installed DDS (all 67 stems)
IDS=$(python3 -c "import json; print(','.join(sorted(json.load(open('kb/community-map.json'))['materials'])))")
(cd tools/texture-forge && .venv/bin/python qa_preview.py \
  --pack ../../assets/worldgen/default --exact --materials "$IDS" \
  --out ../../kb/evidence/qa-preview.html)
python3 kb/tools/build_qa_preview_png.py

# Game verification
for profile in frontier hollows lighting_showcase; do
  out/build/clang-rel/game/app.game --validate-worldgen \
    --worldgen-root="$PWD/assets/worldgen/default" --worldgen-profile=$profile
done
out/build/clang-rel/game/app.game --worldgen-acceptance \
  --worldgen-root="$PWD/assets/worldgen/default" --worldgen-profile=frontier
# GPU captures (known abort after writing start/surface/texture PPMs)
out/build/clang-rel/game/app.game --worldgen-preview \
  --worldgen-root="$PWD/assets/worldgen/default" --worldgen-profile=frontier \
  --worldgen-output=/tmp/ppr-preview --worldgen-gpu-output=/tmp/ppr-preview \
  --width=1280 --height=800
```

## Remaining limitations

- The installed Material Maker binary is still broken; the working route is the
  local patched 1.8 source in `tools/material-maker/`.
- All 67 sets derive omitted channels from the blended final albedo/height and
  the descriptor; the whole glass pane uses the fallback.
- **58 unique primaries** plus nine controlled repeat uses across eight sources
  (autunite/ruby/sulfur `1106`, basalt/gneiss `1215`, calcite/fluorite `1538`,
  diamond/salt `1119`, ice/polluted ice `514`, dirt/laterite `615`,
  obsidian/magma_rock `1103`, sand/snow `1522`). Secondary sources supply blend
  detail.
- **18** sets apply their recorded graph seed; **49** keep their source-distinct
  pre-seed maps. Uranium ore was explicitly re-exported with a distinct seed.
- Crystal disables emissive (`emissive_strength` 0.0) because amethyst is inert;
  its round-4 `131` shard normal uses `normal_scale` 0.65 (0.40 was specific to
  the round-3 `1122` tendrils). Pebbles carries `normal_scale` 1.25 for
  inter-pebble shading. Both values are first-class
  descriptor fields (`Content.cppm` → `SimFramePacket` → `App.Renderer.GpuCaches`),
  so they apply in-game rather than only in the audition renderer.
- The canonical `assets/worldgen/default` pack is current and was restaged into
  the release, dev and debug game deployments. `assets/worldgen/stylized` is a
  separate 242-DDS pack and was not overwritten; transient `/tmp` experiment
  copies are also separate.
- The retake replaced the previous bad donors with community blends; earlier
  export failures remain recorded in `kb/problems.md`.
- Normal green-axis orientation is verified through the BC5 octahedral encode
  (edge p99 1.91°, mean absolute error ~2e-5) and the engine’s direct decode
  path; no dedicated flip-A/B game capture was made.
- Opaque MAT defaults were not decoded against a reference map; the generated
  MAT values are authored from the channel contract and checked for correlation.
- The default game camera/lighting is dark; future sign-off should use a lit
  material turntable or the lighting showcase with an explicit camera.
- The GPU preview aborts at shutdown after writing captures
  (`m_liveDeviceCount == 0`). Ordinary validation, capture-frame and acceptance
  paths exit cleanly.
