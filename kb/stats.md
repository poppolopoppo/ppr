# Structural statistics — original 210-graph harvest

> The catalog has since grown to 277 graphs (275 parsed, 2 failures). These
> frequencies describe the original 210-graph harvest used to build the cards.

Source: `kb/parsed/*.json`, produced by `kb/tools/analyze_ptex.py` from the
graphs in `kb/raw/ptex/`. Every graph parsed; **0 failures**.

- Materials: **210**
- Total node instances (including nested subgraphs): **37,157**
- Graph scopes: **1,963**
- Connections: **42,404**
- Inline shader instances: **1,657** across **72** shader names

Counts include nested subgraph internals. “Materials” counts how many of the
210 graphs contain the node type at least once (original harvest).

## Common node types

| type | materials | occurrences | dominant output channels |
|---|---:|---:|---|
| `blend2` | 147 | 2945 | albedo, roughness, normal, AO, height |
| `math` | 127 | 1975 | roughness, height, normal, metallic |
| `shader` | 124 | 1657 | AO, albedo, roughness, normal |
| `blend` | 137 | 1420 | albedo, roughness, normal, height |
| `fbm` | 62 | 1369 | height/color substrate (mostly via nested graphs) |
| `transform2` | 162 | 1169 | albedo, roughness, normal |
| `tones_step` | 123 | 1129 | roughness, normal, height, albedo |
| `colorize` | 198 | 941 | albedo (141), roughness (36), height (22) |
| `fbm2` | 136 | 920 | albedo, roughness, normal |
| `invert` | 181 | 845 | height (155), roughness (34) |
| `tones` | 151 | 615 | roughness (90), height (28) |
| `shape` | 150 | 572 | albedo, normal, roughness |
| `gaussian_blur` | 148 | 534 | normal, albedo, roughness |
| `uniform_greyscale` | 99 | 510 | metallic (40), emission (37), roughness (32) |
| `warp` | 142 | 472 | normal, albedo, height |
| `gradient` | 117 | 466 | albedo and masks |
| `tiler` | 142 | 422 | albedo, normal, height, roughness |
| `multi_warp` | 104 | 303 | roughness, normal, albedo |
| `smooth_curvature2` | 134 | 248 | albedo, roughness |
| `auto_tones` | 100 | 193 | albedo, roughness, height |
| `normal_map2` | 147 | 161 | normal (142) |
| `dirt` | 72 | 158 | roughness, albedo, normal |
| `remap` | 57 | 149 | albedo, roughness, normal |
| `tonality` | 71 | 133 | normal, albedo, roughness |
| `occlusion2` | 100 | 121 | AO (41) |
| `hbao` | 60 | 105 | AO (51) |
| `adjust_hsv` | 62 | 104 | albedo (44) |
| `edge_detect` | 61 | 100 | roughness, normal, albedo |
| `voronoi2` | 64 | 95 | albedo, normal, height, AO |
| `bevel` | 52 | 88 | normal, roughness, emission |
| `slope_blur` | 40 | 79 | albedo, roughness, normal |
| `tile2x2` | 38 | 71 | albedo, normal, height |
| `circle_splatter` | 31 | 65 | albedo, normal, roughness |
| `bricks3` | 38 | 58 | albedo, roughness, normal |
| `directional_warp` | 20 | 51 | albedo, normal |
| `fbm4` | 15 | 43 | albedo, normal |

“Dominant channels” is reachability from the Material output ports, not a claim
that the node always produces that channel. A node can feed several channels.

## Channel-specific vocabulary

| channel | most common node types in its backward cone | interpretation |
|---|---|---|
| albedo (0) | `blend2`, `colorize`, `adjust_hsv`, `alter_hsv`, `uniform`, `gradient`, `shape` | Height/pattern first, then a gradient or HSV map for colour; `colorize` is the single most common albedo node. |
| metallic (1) | `uniform_greyscale`, `math`, `blend2`, `switch` | Mostly constant or mask-gated metal coverage; rarely a full metal texture. |
| roughness (2) | `tones`, `blend2`, `math`, `tonality`, `invert`, `uniform_greyscale` | Roughness is usually a tonal remap of a mask or height, not an independent noise. |
| emission (3) | `uniform_greyscale`, `blend2`, `colorize`, `invert` | Emission is a mask/constant, often gated by a colour or height selection. |
| normal (4) | `normal_map2`, `normal_map`, `blend2`, `transform2`, `warp` | Height → normal_map2 is the dominant path; `normal_map` is the older variant. |
| AO (5) | `hbao`, `occlusion2`, `shader` (denoise/curvature), `blend2`, `invert` | AO is a derived height pass, usually blurred/denoised; `occlusion2` is the lighter old node, `hbao` the modern one. |
| height (6) | `invert`, `blend2`, `fbm`, `fbm2`, `tones`, `shape`, `tiler` | Height is the substrate. `invert` is extremely common immediately before the Material height port. |

## Frequent semantic chains

The raw chain counter is dominated by `blend2` runs and subgraph plumbing. The
following are the meaningful sequences after removing `ios`, `remote`, `graph`,
`buffer`, `reroute`, and `portal`.

| chain (output → backward) | count | channels | reading |
|---|---:|---|---|
| `blend2 → blend2 → blend2` | 377 | albedo 273, roughness 42 | Layered masks/patterns stacked before a colour or tonal map. |
| `blend2 → blend2 → colorize` | 77 | albedo 65 | Multi-mask height/mask, then a colour ramp. |
| `blend2 → blend2 → tones` | 31 | roughness 21 | Mask stack → tonal remap for finish. |
| `blend2 → colorize → blend2` | 27 | albedo 17 | Colour-ramped layer blended back into a mask. |
| `blend2 → tones → blend2` | 24 | roughness 15 | Tonal mask inserted between blend stages. |
| `blend2 → blend2 → alter_hsv` | 20 | albedo 20 | Pattern → hue/saturation variation. |
| `adjust_hsv → blend2 → blend2` | 20 | albedo 20 | HSV-adjusted layer blended into the stack. |
| `math → math → math` | 19 | normal 5, AO 5, height 5 | Arithmetic remap chain, often for masks or metallic coverage. |
| `blend2 → alter_hsv → blend2` | 17 | albedo 16 | Hue-shifted break-up layer. |
| `blend2 → blend2 → colorize → blend2` | 15 | albedo 13 | Ramp-painted layer inside a stack. |

At the derived-channel end, the most common observed sequences are:

| chain | count | channel | reading |
|---|---:|---|---|
| `buffer → shader → buffer` | 184 | AO 133 | Blur/denoise around a curvature or HBAO shader. |
| `graph → invert → ios` | 96 | height 95 | Subgraph output inverted before height export (height convention). |
| `normal_map2` (terminal) | 142 | normal | Height → tangent normal. |
| `occlusion2` (terminal) | 41 | AO | Direct height → AO. |
| `hbao` (terminal) | 51 | AO | Height → HBAO. |
| `tones` (terminal) | 90 | roughness | Tonal remap → finish. |
| `uniform_greyscale` (terminal) | 40 / 37 / 32 | metallic / emission / roughness | Constant or mask-gated channel. |

## Parameter ranges (observed, not recommendations)

These are the min–max values across every instance, including nested graphs.
They are working evidence for cards, not engine limits.

| node | parameter | observed range | sample count |
|---|---|---|---:|
| `fbm` | `scale_x` / `scale_y` | 1–127 / 1–26 | 124 |
| `fbm` | `iterations` | 1–18 | 124 |
| `fbm` | `persistence` | 0.28–1.0 | 124 |
| `fbm2` | `scale_x` / `scale_y` | 1–2048 / 0.0001–2048 | 268 |
| `fbm2` | `iterations` | 1–10 | 272 |
| `fbm3` | `scale_x` / `scale_y` | 1–80 / 1–80 | 102 |
| `fbm4` | `scale_x` / `scale_y` | 1–32 / 1–32 | 30 |
| `fbm4` | `lacunarity` | 1–3 | 30 |
| `blend2` | `amount1` | 0–15 | 294 |
| `blend2` | `blend_type1` | 0–21 (enum) | 294 |
| `warp` | `amount` | 0–1.015 | 284 |
| `warp` | `eps` | 0–3.21 | 284 |
| `tiler` | `scale_x` / `scale_y` | 0.003–23.19 / 0.001–2.0 | 274 / 270 |
| `tiler` | `tx` / `ty` | 1–500 | 282 |
| `tiler` | `overlap` | 0–14 | 284 |
| `normal_map2` | `strength` | -5–15 | 294 |
| `normal_map2` | `size` | 9–12 (exponent) | 294 |
| `voronoi2` | `scale_x` / `scale_y` | 1–512 / 2–512 | 128 |
| `voronoi2` | `randomness` | 0.6–1.0 | 128 |
| `voronoi2` | `stretch_x` / `stretch_y` | 0.46–2.65 / 0.53–1.67 | 128 |
| `bricks3` | `rows` / `columns` | 1–30 / 1–19 | 70 |
| `bricks3` | `mortar` | -0.24–0.33 | 76 |
| `bricks3` | `bevel` | 0–0.28 | 76 |
| `shape` | `radius` | 0.01–1.95 | 296 |
| `shape` | `sides` | 0–32 | 300 |
| `shape` | `edge` | -3.1–3.07 | 300 |

`tones` and `colorize` have no scalar ranges because their controls are gradient
objects and enum choices; they are analyzed as colour mapping, not numeric
ranges. `occlusion2` and `hbao` expose generic `paramN` names in the harvested
instances, so their parameter meanings are **UNVERIFIED** until matched to the
node definition.

## Shader vocabulary

72 shader names were observed. The most common, by instance count and material
coverage:

| shader | instances | materials | role observed |
|---|---:|---:|---|
| Mingle | 379 | 58 | Layer mingling / pattern mixing |
| Mingle Extended | 204 | 58 | Extended mingle variant |
| Gaussian blur X/Y HQ | 266 | 40 | Separable high-quality blur |
| HBAO | 123 | 78 | Height-based ambient occlusion |
| Denoiser | 123 | 78 | Smart denoise around HBAO |
| Kuwahara Filter | 63 | 33 | Painterly edge-preserving filter |
| Curvature | 60 | 12 | Multi-scale convexity/concavity |
| Multi Warp | 55 | 21 | Multi-octave domain warp |
| Levels | 48 | 9 | Tonal remap |
| Add Tiler | 40 | 2 | Tiled instance placement with randomness |
| Morphology Dilation | 37 | 20 | Mask growth |
| Directional Warp | 27 | 17 | Directional/stroke-like warp |

This is the library’s “shader escape hatch”: when a built-in node cannot express
the effect, authors embed a shader node with named controls. The KB records the
effect and ranges, not the GLSL body.

## Takeaways for the cards

1. **Height-first is real.** The dominant output path is pattern/mask → height →
   `normal_map2` / `occlusion2` / `hbao`, with `invert` frequently correcting the
   height sign before export.
2. **Colour is mapped, not painted.** `colorize` appears in 198 of the original 210 graphs and
   is the most common albedo driver. Most materials are a grayscale structure plus
   a gradient ramp, not a full-colour texture.
3. **Roughness is a tonal remap.** `tones`, `tonality`, `invert`, and `math` are
   the roughness vocabulary; independent roughness noise is rare.
4. **Metal and emission are masks.** `uniform_greyscale` + `math`/`blend2` gate
   them; they are not full-field textures except for pure metals.
5. **AO is derived and filtered.** `hbao`/`occlusion2` followed by blur/denoise is
   the standard AO chain; `occlusion2` is the older, cheaper path.
6. **Tiling is explicit.** `tiler`, `tile2x2`, and periodic noise scales are used
   heavily; “make it tile” is a graph operation, not a post-process.
7. **Subgraphs are the unit of reuse.** Large materials are libraries of nested
   graphs (`graph` type), not flat spaghetti. The KB cards should mirror that.
