# `.ptex` format — observed

This describes only structures observed in the harvested stylized-tag graphs.
Five diverse files were opened for this phase:

| id | title | MM version | top nodes | top connections | max subgraph depth | inline shader nodes |
|---|---|---:|---:|---:|---:|---:|
| 129 | Stylized Wooden Planks | 0.95a | 9 | 11 | 1 | 0 |
| 111 | Stylized Forest Ground | 0.94 | 32 | 41 | 1 | 1 |
| 950 | Stylized Stone 2 | 1.3 | 81 | 108 | 4 | 0 |
| 1215 | Stylized Rock Cliff | 1.4 | 181 | 220 | 6 | 2 |
| 2014 | Stylized Tree Bark | 1.8 | 146 | 172 | 3 | 0 |

The files are UTF-8 JSON. Graph size is unrelated to visual complexity: 1215 is
a 181-node cliff, while 129 is a 9-node plank material that still reads clearly.

## Container

A `.ptex` file is one graph object. Observed top-level keys:

| key | type | meaning |
|---|---|---|
| `type` | string | `"graph"` at the top level |
| `name` | string | internal graph name, often numeric or `_Node_<id>` |
| `label` | string | editor label, usually `"Graph"` |
| `shortdesc`, `longdesc` | string | optional documentation |
| `parameters` | object | graph-level exposed parameters (often empty) |
| `nodes` | array | node objects |
| `connections` | array | edge objects |
| `seed_int` | integer | graph seed (not present in every file) |
| `scroll_offset` | object | editor viewport only |
| `preview` / other editor keys | various | ignored by analysis |

`export_paths` belongs to the output node, not the graph. Values are absolute
machine paths from the author’s machine (for example a Windows `D:/Texture/...`
path); they are never a download or render instruction.

## Node object

A node instance has these observed fields:

| key | required | meaning |
|---|---|---|
| `name` | yes | unique instance name inside its graph; connections use this, not `type` |
| `type` | yes | node definition id (`bricks`, `fbm2`, `graph`, `shader`, ...) |
| `parameters` | usually | instance parameter values keyed by the definition’s parameter names |
| `node_position` | usually | editor position `{x, y}`; not semantic |
| `seed` / `seed_int` / `seed_locked` | optional | per-node randomness |
| `version` | optional | node definition version for upgraded graphs |
| `connections`, `nodes` | subgraphs only | inline nested graph |
| `label`, `shortdesc`, `longdesc` | subgraphs only | nested graph metadata |
| `shader_model` | shader nodes only | embedded shader definition |
| `ports` | `ios` nodes only | explicit input/output port definitions |
| `widgets` | `remote` nodes only | exposed-widget metadata |
| `export_paths`, `export_last_target` | output nodes only | author export settings |
| `generic_size`, `size`, `preview`, `scroll_offset` | optional | editor/UI state |

Instance names are not stable across files. `blend_2` in one graph is unrelated
to `blend_2` in another. Never key a technique by instance name.

## Connections

Each edge is:

```json
{"from": "source_instance", "from_port": 0, "to": "target_instance", "to_port": 0}
```

Ports are zero-based. A node may have several inputs and outputs. Edges do not
carry a type; the node definition and port index define the meaning. A single
output can fan out to many inputs (for example a height field feeding colorize,
normal_map, and occlusion2).

## Parameters and value types

Observed parameter values:

- numbers (integers or floats), booleans, strings;
- enums encoded as integers (`blend_type`, `noise`, `mode`, `pattern`);
- `Color` objects: `{"type":"Color","r":...,"g":...,"b":...,"a":...}`;
- `Gradient` objects: `{"type":"Gradient","points":[{"pos":...,"r":...,"g":...,"b":...,"a":...}],"interpolation":N}`;
- fixed-size numeric arrays for some shader/vector controls.

Parameter names are definition-specific. Generic names (`param0`, `param1`, ...)
appear on nested `graph` instances and `remote` nodes; their meaning is supplied
by the nested graph’s `widgets` or `ports`, not by the name.

## Subgraphs

A subgraph is an ordinary node with `type: "graph"` (or a graph-library type such
as `fast_blur` or `hbao`) that carries its own `nodes` and `connections` inline.
The instance’s `parameters` are `param0..paramN`, mapped to controls by a
`remote` node inside the nested graph.

Observed nested structure:

- `ios` nodes named `gen_inputs` / `gen_outputs` define the subgraph boundary.
  Their `ports` array gives `name`, `type` (`f`, `rgb`, `rgba`, ...), and optional
  descriptions.
- `remote` nodes named `gen_parameters` carry `widgets`; each widget names a
  `paramN` and lists `linked_widgets` that point at inner node/widget pairs.
- Nested graphs can be four to six levels deep (950 and 1215). The same node type
  can appear as a library instance or as an inline graph.
- A subgraph’s `label` / `shortdesc` / `longdesc` describe the reusable effect
  (for example “Smooth Curvature”, “HBAO”, “Fast Blur”).

This is how the library packages reusable techniques. For the KB, a subgraph is
a named technique boundary; its internals are analyzed like a normal graph.

## Shader nodes

`type: "shader"` nodes embed a `shader_model` object. Observed fields:

| key | meaning |
|---|---|
| `name` | shader/function name, for example `Curvature`, `HBAO` |
| `instance` | GLSL body with `$(name)` and `$parameter` placeholders |
| `global` | shared helper GLSL |
| `inputs` | input definitions (`name`, `type`, default, function flag) |
| `outputs` | output expressions and types (`f`, `rgba`, ...) |
| `parameters` | shader controls with labels, ranges, defaults |
| `longdesc`, `code` | optional documentation/code fragments |

These nodes are the escape hatch for effects that the built-in nodes do not
cover: multi-scale curvature, HBAO, smart denoise, SDF shapes. In cards, record
the **intent and parameter range**, never paste the shader body.

## Output node and channel mapping

The output is a node whose `type` is `material` or `material_tesselated` and whose
`name` is normally `Material`. Its `parameters` hold fallback constants:
`albedo_color`, `metallic`, `roughness`, `emission_energy`, `normal`, `ao`,
`depth_scale`, `sss`, `flags_transparent`, `size`.

Connections into it establish the channel mapping. Across the original 210 harvested
graphs, the observed target ports are:

| `to_port` | destination | confidence |
|---:|---|---|
| 0 | albedo | high — every graph connects it |
| 1 | metallic | high — connected by metal graphs |
| 2 | roughness | high — most graphs |
| 3 | emission | high — emissive graphs |
| 4 | normal | high — 196 graphs |
| 5 | AO | high — 168 graphs |
| 6 | depth / height | high — 174 graphs; the input that drives displacement |
| 7 | rare extra input | low — 10 graphs; semantics not established |
| 8 | rare extra input | low — 2 graphs; semantics not established |

Ports 0–6 are sufficient for every card in this KB. Do not use 7/8 without
checking the specific node definition.

When a port is unconnected, the matching scalar/color parameter is the constant
value. For example, 129 leaves metallic at 0 and roughness at 0.9, while its
bricks/height graph drives albedo, normal, AO, and depth.

## Observed top-level patterns in the five files

### 129 — Stylized Wooden Planks

A small graph: `bricks` produces the plank height, blended with a nested noise
graph; `colorize` + `adjust_hsv` produce wood color; `normal_map`, `occlusion2`,
and `invert` derive normal, AO, and depth. This is the canonical
height-first + gradient-map + derived-channel pattern.

### 111 — Stylized Forest Ground

An SDF `shader` (`sdVesica`) → `sdshow` → gradient, then `circle_splatter` for
ground detail, a `tiler` for scattered stones, FBM layers, `warp`/`tile2x2` for
organic breakup, `smooth_curvature`, `normal_map`, `occlusion`, and colorize/HSV.
It demonstrates SDF shapes, splatter, tiling, and multi-scale warping in one
graph.

### 950 — Stylized Stone 2

81 nodes, mostly `blend2`, `tones`, `fbm2`, `colorize`, `gaussian_blur`,
`warp`, and `voronoi2`, with three inline subgraphs and a `remote`/`ios`
parameter surface. It is a layered stone recipe: broad voronoi masses, tonal
shaping, color ramp, then normal/AO/depth.

### 1215 — Stylized Rock Cliff

181 nodes and 32 inline `graph` instances, up to six levels deep. Core vocabulary:
`blend2`, `multi_warp`, `clouds_noise`, `edge_detect`, `bevel`, `hbao`,
`tones`/`auto_tones`/`tones_step`, `colorize`, and `iterate_buffer`. It is a
library-of-subgraphs material rather than a flat graph. Only two `shader` nodes
are used at the top level, but nested shader nodes implement HBAO and curvature.

### 2014 — Stylized Tree Bark

146 nodes: `blend2`, `transform2`, `buffer`, `slope_blur2`, `gaussian_blur`,
`fbm4`, `directional_warp`, `tiler`, `splatter`, `hbao`, `auto_tones`,
`quantize`. It shows the modern 1.8 vocabulary: directional warping, slope blur,
high-quality blur, and explicit tiling nodes.

## Reading rules for the KB

1. Parse `nodes` and `connections` by instance name within each graph scope.
2. Recurse into `nodes` on graph nodes; do not merge nested scopes.
3. Treat `type` as the definition id; `name` is only an instance id.
4. Resolve `paramN` through the nested `remote` widgets when possible; otherwise
   mark the parameter **UNVERIFIED**.
5. Ignore editor fields (`node_position`, `scroll_offset`, `preview`, `export_paths`).
6. Never execute or export a community graph. Read it.
7. Record the file id and graph scope for every extracted technique.
