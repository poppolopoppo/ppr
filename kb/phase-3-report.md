# Phase 3 checkpoint — structural extraction

## What was done

- Wrote `kb/tools/analyze_ptex.py`, a tolerant parser for the harvested `.ptex`
  JSON.
- It recurses through inline subgraphs, resolves `graph` outputs through their
  `gen_outputs` boundary, traces each Material output port backward, classifies
  nodes by channel reachability, extracts scale bands, and records inline shader
  nodes without copying their code.
- Ran it over all 210 graphs; every file parsed.
- Wrote `kb/stats.md` with common node types, semantic chains, channel
  vocabulary, parameter ranges, and shader-name frequency.
- Downloaded Material Maker's own 399 `.mmg` node definitions to
  `kb/raw/node_defs/` and generated `kb/nodes.md` from them.

## Files written

- `kb/tools/analyze_ptex.py`
- `kb/parsed/<id>.json` — 210 records.
- `kb/stats.json` — aggregate machine-readable statistics.
- `kb/stats.md` — readable analysis.
- `kb/tools/fetch_node_defs.py`
- `kb/raw/node_defs/*.mmg` — 399 definitions, 0 download failures.
- `kb/tools/build_nodes_md.py`
- `kb/nodes.md` — 251 observed node types, aliases merged, builtins and custom
  embedded types separated.
- `kb/progress.md` updated.

## Counts

- Graphs analyzed: **210 / 210**.
- Parse failures: **0**.
- Node instances (with nested scopes): **37,157**.
- Graph scopes: **1,963**.
- Connections: **42,404**.
- Inline shader instances: **1,657** across **72** shader names.
- Observed node types: **251**; **227** have a repository `.mmg` definition.
- Node definitions downloaded: **399 / 399**.

## Key findings

- `colorize` appears in **198 / 210** graphs and is the dominant albedo driver:
  the library is grayscale-structure-plus-gradient, not full-colour painting.
- `blend2` is the dominant mixer (147 graphs, 2,945 instances).
- `normal_map2` drives normal in 142 graphs; `occlusion2`/`hbao` drive AO.
- `tones`, `tonality`, `invert`, and `math` are the roughness vocabulary.
- `uniform_greyscale` + `math`/`blend2` gate metal and emission.
- `invert` is extremely common immediately before the height port, confirming a
  height-sign convention that must be checked when building our own graphs.
- `tones`/`colorize` parameters are gradient/colour objects, not scalar ranges.
- `occlusion2`/`hbao` expose generic `paramN` names in harvested instances;
  their per-port names remain **UNVERIFIED** until matched to definitions.

## Problems and decisions

- The first analyzer version summarized parameters globally; it was corrected to
  `node_parameters_by_type`, then the whole corpus was re-run.
- Aggregation initially assumed every parameter summary was numeric; fixed.
- Scale bands are a tertile of observed scale-like parameters **per material**.
  They are a navigation aid, not a semantic claim.
- The raw chain counter is dominated by `blend2` runs and subgraph plumbing;
  `kb/stats.md` reports the semantic chains after removing scaffolding.

## Next step

Phase 4: write 25–40 reusable technique cards in `kb/cards/`, prioritized by
frequency, with provenance and explicit `validated: false` until Phase 5 renders
each minimal graph.
