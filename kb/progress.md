# Progress

Last updated: full 67-material community sample pack installed, gated and validated (round 4: seven materials re-sourced from owner-named samples).

## Done

- **Phase 0 — Orient.** 91-material pack audited; 25-material launch set;
  `kb/needs.md`, `kb/conventions.md`.
- **Phase 1 — Harvest.** 277 CC0/stylized graphs + previews; 2 parse failures
  (`381`, `385`); `kb/manifest.json`, `kb/credits.md`, `kb/raw/catalog.json`.
- **Phase 2–4 — Format, parse, cards.** `.ptex` schema documented;
  275/277 graphs parsed; **399** node definitions; **34** technique cards.
- **Phase 5–6 — Executable cards and gates.** Deterministic fallback renderer;
  tiling, channel, contact-sheet and runner gates; missing channels now fail
  explicitly.
- **Phase 7 — Install.** 67 materials × 4 DDS = **268** installed;
  268/268 canonical 256²/9-mip DDS; manifests written.
- **Phase 8 — Game.** 4 worlds validate; GPU previews; final
  `--worldgen-acceptance` PASS (378 texture entries).
- **Material Maker Linux fix.** Patched 1.8 source + Godot 4.7.2 +
  Xvfb/lavapipe; 10/10 consecutive five-map exports. The wrapper now stops
  after the CLI `Done` marker so finished exports release their slot.
- **Full port.** **67** PPR texture sets from community graphs: **58 unique
  primaries + 9 controlled repeat uses** across eight sources (autunite/ruby/
  sulfur `1106`, basalt/gneiss `1215`, calcite/fluorite `1538`, diamond/salt
  `1119`, dirt/laterite `615`, ice/polluted ice `514`, obsidian/magma_rock
  `1103`, sand/snow `1522`). Used sources: 59 CC0, 3 CC-BY, 1 CC-BY-SA.
  Twenty retakes use primary + donor channel blends or spatial masks;
  8 older secondary sources supply blend detail for chalk, slime, salt, ice,
  pumice, obsidian, rust, algae, magma and water. Mapping:
  `kb/community-map.json`; maps: `kb/community-generated/`; credits:
  `kb/community-generated/credits.md`.
- **Natural-material retakes.** 20 flagged targets replaced using community
  samples only, with one structure owner per region: direct controls for pebbles
  and magma; single-structure rocks for anhydrite, breccia, gneiss, tuff,
  aluminum and salt; colour-only donors for calcite, gypsum, iron ore, rust,
  wolframite and polluted ice; masked mineral composites for copper, autunite,
  diamond, emerald, fluorite and ruby. A second 8-material pass retook autunite,
  crystal, diamond, emerald, pebbles, magma, laterite and gneiss from the
  owner's named community pool. No authored/procedural maps. Evidence:
  `kb/evidence/mm-retake-contact.png`, `kb/evidence/mm-retake8-contact.png`,
  `kb/retake-list.md`, `kb/retake-pipeline-audit.md`.
- **Round 2 retakes and magma_rock.** Owner-flagged autunite, crystal, diamond,
  emerald and pebbles replaced, ruby recoloured, and `magma_rock` added as a
  second use of `1103` with element/material/pack registration. Five retakes
  prefer single sources over wide fade blends.
- **Round 3 retakes.** Owner rejected crystal, emerald and pebbles as "ugly and
  completely wrong"; all three were re-sourced from the stylized CC0 pool as
  single-source recipes: crystal `1122` (violet druse grade with tendril
  knockback), emerald `918` (dark teal-beryl grade), pebbles `1730` (ochre-desat
  river gravel with stronger relief). Auditioned across four graded rounds and
  independently audited before install; see `kb/retake-list.md`.
- **Round 4 owner-named sources.** crystal `131`, sand `1522`, anhydrite `783`,
  regolith `278`, chalk `1954`, dolomite `1416` and conglomerate `720`, each as
  a single-source recipe with a minimal grade where the raw read needed it.
  Three are CC0, three CC-BY and one CC-BY-SA, credited in the evidence table.
  See `kb/retake-list.md` and `kb/evidence/mm-replace4-contact.png`.
- **Pipeline cleanup.** Rejected authored fallbacks archived; legacy fallback
  allow-list added; normal/AO derived from final height; cross-channel
  coherence gate added; installed DDS verified against source maps 67/67; stale
  build deployments restaged from the canonical default pack.
- **Seed variation.** 18 community sources apply their material seed
  (`seed_applied: true`); 49 keep their source-distinct pre-seed maps. Uranium
  ore (`998`, seed 1061) was re-exported with a different seed.
- **Preview regeneration.** `kb/evidence/qa-preview.html` (interactive, 67
  materials), `qa-preview.png`, `qa-preview-channels.png`,
  `mm-port-contact.png`, `mm-retake3-contact.png`, `mm-replace4-contact.png`,
  `mm-rework-contact.png`, and fresh game captures.

## Final counts

- Harvested graphs: **277**; parsed **275**, failures **2**.
- Technique cards: **34**; validated **25**.
- Materials installed: **67** community-derived (59 CC0, 3 CC-BY, 1 CC-BY-SA).
- Primary sources: **58 unique + 9 controlled repeat uses** across eight sources; no uncontrolled repeats.
- DDS installed: **268**; layout failures **0**.
- Gate failures: **0** (67/67; `glass` and seven cloud/gas sets use the
  documented flat exception).
- Coherence hard checks: **21/21** audited materials pass (zero violations).
- Installed DDS verification: **67/67** match current source maps.
- Provenance chain: **67/67** (`kb/tools/verify_provenance.py`): sources,
  licenses, graph copies, DDS layout and manifest hashes all agree.
- Game worlds validated: **4**; acceptance **PASS** (376 texture entries; sand/snow share one deduped normal).

## Known limitations

- The **installed** Material Maker binary still crashes; the working route is
  `tools/material-maker/` (local patched source + Xvfb/lavapipe).
- Channels omitted by a community graph are derived from the final albedo and
  the authored descriptor; `glass` uses the fallback pane because the CC0
  leaded-glass sample was unsuitable.
- Eight early source graphs failed or exported unusable maps and were replaced
  with distinct CC0 backups: `1619→698` coal, `403→213` dolomite, `738→73`
  phosphorite, `777→1654` ruby, `225→643` steam, `604→405` pebbles (later
  `478`, now `1730` in round 3), `1193→2008` polluted ice, `776→426` diamond.
- Round 3 export failures: `867` and `1226` carry parallax stacks that bake flat
  noise and were rejected; `885`, `777` and `311` fail Material Maker export;
  `1730`/`545`/`1126`/`617` failures from earlier rounds were missing `.ptex`
  downloads, since resolved.
- Gas/particle albedos are stylized cloud remaps of CC0 surface graphs rather
  than volumetric simulations.
- Remaining weak materials: water (still `487`), granite (blocky source), glass
  (fallback pane), obsidian (very dark), salt (no hopper source), diamond and
  fluorite (medium sample proxies), and the abstract gas/steam sets.
- GPU preview aborts at shutdown after writing captures; ordinary validation,
  capture-frame and acceptance paths exit cleanly.
- Normal green-axis is verified by BC5 octahedral edge p99 1.91° and the engine
  decode path, not a dedicated flip-A/B capture.

## Retake status

- **Applied.** All 20 original natural-material retakes are installed and
  gate-clean; further rounds replaced owner-flagged and owner-named sets.
  Round 4 ships crystal, sand, anhydrite, regolith, chalk, dolomite and
  conglomerate from the owner's named samples. See `kb/retake-list.md`,
  `kb/evidence/mm-retake-contact.png`, `mm-retake5-contact.png`,
  `mm-retake3-contact.png` and `mm-replace4-contact.png`.

## Next (optional)

- Add a lit material turntable/close-up capture for final art sign-off.
- Re-export the remaining 49 pre-seed community sets if a fully seeded
  provenance pass is wanted; they are already source-distinct.

## Key files

- `kb/final-report.md` — result, evidence, weak materials, caveats.
- `kb/phase-0-report.md` … `kb/phase-8-report.md` — per-phase checkpoints.
- `kb/needs.md`, `kb/conventions.md`, `kb/problems.md`.
- `kb/cards/`, `kb/card_graphs/`, `kb/generated/` (fallback provenance).
- `kb/community-map.json`, `kb/community-generated/` (installed sources).
- `kb/evidence/` — QA previews, port contact/credits, game captures, DDS
  measurements.
- `skill/SKILL.md`, `skill/gates/`.
- `tools/material-maker/` — working Linux CLI setup, patch, wrapper and gate
  evidence.
- `assets/worldgen/default/materials.manifest.json`,
  `assets/materials.manifest`.
