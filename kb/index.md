# Technique card index

One line per reusable technique. Retrieve 3–5 cards per material brief.
`validated` becomes true only after the card's minimal graph renders and
its effect is visible in the exported maps.

| card | effect | drives | validated |
|---|---|---|---|
| [`bark-directional`](cards/bark-directional.md) | Vertical bark grooves, plates and lenticels with directional flow. | height, albedo, normal, roughness, AO | false |
| [`bedded-sediment`](cards/bedded-sediment.md) | Deposited horizontal beds with internal laminae and truncated bed tops. | height, albedo, normal, AO, roughness | true |
| [`brick-bond`](cards/brick-bond.md) | Readable brick/block bond with mortar, bevel and chipped arrises. | height, normal, AO, albedo, roughness | true |
| [`cavity-ao`](cards/cavity-ao.md) | Derive AO from height cavities and keep it relative to the surface. | AO | true |
| [`conchoidal-glass-scars`](cards/conchoidal-glass-scars.md) | Broad curved fracture scars with sharp rims on a glassy body. | height, normal, AO, albedo, roughness | true |
| [`cross-bed-laminae`](cards/cross-bed-laminae.md) | Fine oblique laminae inside a larger bed, with erosion/truncation at the top. | height, albedo, normal, roughness | true |
| [`curvature-mask`](cards/curvature-mask.md) | Extract convex/concave regions as a reusable mask. | mask for albedo, roughness, AO, metallic | false |
| [`directional-streaks`](cards/directional-streaks.md) | Pull detail into directional strokes for bark, wood, cloth or flow. | height, albedo, normal, roughness | false |
| [`dirt-composite`](cards/dirt-composite.md) | Friable soil with aggregates, roots and small voids. | height, albedo, normal, roughness | true |
| [`domain-warp`](cards/domain-warp.md) | Bend a pattern with a second noise field to remove procedural straightness. | height, albedo, normal, roughness | true |
| [`edge-wear`](cards/edge-wear.md) | Mask exposed edges and arrises for wear, chipping or dust. | albedo, roughness, metallic, height | false |
| [`emissive-fissure`](cards/emissive-fissure.md) | Hot glow confined to cracks and exposed melt. | emission, albedo, roughness | true |
| [`emissive-mask`](cards/emissive-mask.md) | Confine emission to a spatial footprint instead of making the whole surface glow. | emission | true |
| [`exposed-crystal-pockets`](cards/exposed-crystal-pockets.md) | Partly buried crystal pockets with planar faces and worn arrises. | height, normal, albedo, AO, roughness | true |
| [`fissile-shale-plates`](cards/fissile-shale-plates.md) | Thin, sharp shale leaves and lips with anisotropic relief. | height, normal, AO, roughness, albedo | true |
| [`folded-gneiss-ribbons`](cards/folded-gneiss-ribbons.md) | Folded quartz/feldspar ribbons with dark mica partings. | albedo, height, normal, roughness | true |
| [`gradient-map-coloring`](cards/gradient-map-coloring.md) | Map a grayscale structure or mask to a controlled colour ramp instead of painting full-colour texture. | albedo; reusable as a phase mask | true |
| [`hard-edge-posterize`](cards/hard-edge-posterize.md) | Snap values into a few hard steps for a painted/cel look. | albedo, height, mask; avoid on normal/roughness unless intentional | true |
| [`height-first-stack`](cards/height-first-stack.md) | Build all PBR channels from one shared height field so relief, AO, normal and roughness agree. | height, normal, AO, albedo, roughness | true |
| [`interlocking-granite`](cards/interlocking-granite.md) | Interlocking feldspar/quartz/mica mosaic with grouped mineral patches. | albedo, height, normal, roughness | true |
| [`jointed-columnar-rock`](cards/jointed-columnar-rock.md) | Blocky jointed rock with columns, cross-joints and beveled edges. | height, normal, AO, albedo, roughness | true |
| [`metal-mask`](cards/metal-mask.md) | Restrict metallic response to exposed conductor and keep oxide/host dielectric. | metallic; also affects roughness/albedo ownership | true |
| [`multi-scale-fbm`](cards/multi-scale-fbm.md) | Layer macro, mid and micro noise without losing the material identity. | height, albedo, normal, roughness | true |
| [`painterly-kuwahara`](cards/painterly-kuwahara.md) | Edge-preserving painterly abstraction of a noisy source. | albedo, height, normal | false |
| [`plank-grain`](cards/plank-grain.md) | Wood planks with anisotropic grain, joints and worn edges. | albedo, height, normal, roughness, AO | false |
| [`rock-planar-break`](cards/rock-planar-break.md) | Planar breaks and fractured rock faces with sharp ledges. | height, normal, AO, albedo, roughness | true |
| [`roughness-from-mask`](cards/roughness-from-mask.md) | Drive roughness from phase masks and micro-height instead of a flat scalar. | roughness | true |
| [`sand-ripples`](cards/sand-ripples.md) | Wind-sorted sand ripples with a soft granular surface. | height, albedo, normal, roughness | false |
| [`scatter-pebbles`](cards/scatter-pebbles.md) | Scatter discrete clasts with varied scale/rotation and contact shadows. | height, albedo, normal, AO, roughness | false |
| [`tile-atlas-scatter`](cards/tile-atlas-scatter.md) | Reuse a small set of variants through an atlas and scatter them without visible repetition. | albedo, height, normal, AO, roughness | false |
| [`tiling-safe-warp`](cards/tiling-safe-warp.md) | Warp detail without breaking the 4 m tile seam. | height, albedo, normal, roughness | true |
| [`translucent-fake`](cards/translucent-fake.md) | Fake transmission/translucency with pale value, low roughness, frost/bubble masks and the Material sss flag. | albedo, normal, roughness, AO; PPR descriptor carries transmission/absorption | true |
| [`vesicular-pumice`](cards/vesicular-pumice.md) | Merged stretched vesicles, broken septa and a rough pale body. | height, normal, AO, roughness, albedo | true |
| [`water-ripples`](cards/water-ripples.md) | Low intersecting ripples and caustic crests for a stylized liquid surface. | albedo, normal, roughness (and descriptor optics) | true |

## Neighbour documents

- `kb/needs.md` — full 66-texture port and the 25-material launch briefs.
- `kb/conventions.md` — engine/Forge contract, channel packing, colour space, swap contract.
- `kb/nodes.md` — verified Material Maker node vocabulary.
- `kb/stats.md` — corpus frequencies, chains, parameter ranges.
- `kb/ptex-format.md` — observed `.ptex` schema.
- `kb/card_graphs/` — one minimal graph per card.
- `skill/gates/` — executable tiling, channel and contact-sheet gates.
