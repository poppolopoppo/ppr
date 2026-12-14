# Phase 2 checkpoint — format

## What was done

Opened five diverse graphs and documented only observed structure:

| id | title | nodes | key observations |
|---|---|---:|---|
| 129 | Stylized Wooden Planks | 9 | smallest graph; bricks → blend → normal/AO/height; colorize + HSV |
| 111 | Stylized Forest Ground | 32 | inline SDF shader, splatter, tiler, FBM, warp, curvature |
| 950 | Stylized Stone 2 | 81 | blend2/tones/FBM/voronoi stack, nested subgraphs, ios/remote |
| 1215 | Stylized Rock Cliff | 181 | 32 inline graphs, HBAO/denoise/curvature shaders, 6-level nesting |
| 2014 | Stylized Tree Bark | 146 | directional warp, slope blur, modern 1.8 vocabulary |

Documented container fields, node fields, connection schema, parameter value
types, subgraphs (`ios`/`remote`), embedded shader models, output node ports, and
reading rules. The Material output port mapping was verified against the corpus:
0 albedo, 1 metallic, 2 roughness, 3 emission, 4 normal, 5 AO, 6 height; ports
7–8 are rare and unverified.

## Files written

- `kb/ptex-format.md`
- `kb/progress.md` updated.

## Problems and decisions

- A non-numeric top-level graph `name` with empty `export_paths` crashes the
  native exporter; this is a tool issue, not a format rule. Recorded in
  `kb/problems.md`.
- No community graph was rendered or exported.

## Next step

Phase 3: structural extraction script and corpus statistics.
