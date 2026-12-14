# Material needs — full 67-texture port

Source catalog: `assets/worldgen/default` registers **92 materials** (91 plus the new `magma_rock`). They
resolve to **67 unique texture sets**: 64 natural/particle materials plus three
service-bay metal sets, excluding the shared `lab_white` and `bay_tread_albedo`
controls. All 67 are now ported from distinct Material Maker community graphs
(59 used sources CC0, three CC-BY and one CC-BY-SA, all credited); the
original 25-surface launch table is retained as the first tranche.

The target look is the painterly, high-contrast colony plate in
`docs/PPR.png`: chunky readable masses, warm sediment, cold blue water, violet
crystals, near-black carbon, and strong silhouettes at 32–64 px. Materials must
read as game elements, not as generic photoscans.

**Status:** all **67** texture sets installed from **community samples**
(59 used sources CC0, three CC-BY, one CC-BY-SA): **58 unique primaries + 9
controlled repeat uses**, with donor blends/masks and older secondary blend
sources, gated **67/67**, packed to **268** DDS. Twenty natural materials were
retaken in the first pass and further rounds replaced owner-flagged and
owner-named sets.
Mapping and credits are in `kb/community-map.json` and
`kb/community-generated/credits.md`; weak materials are named in
`kb/final-report.md`.

## Launch set (first tranche)

| id | display | rep | shading | channels | one-line brief |
|---|---|---|---|---|---|
| `sandstone` | Sandstone | terrain | diffuse | C N A R H E M | Warm ochre-to-rust deposited beds, 3–7 major beds with 3–9 px cross-laminae, soft granular cement, no gravel clasts. |
| `limestone` | Limestone | terrain | diffuse | C N A R H E M | Pale cream-grey benches with 1–3 px clay seams, subtle shell grit and crystalline sparkle, quiet relief. |
| `shale` | Shale | terrain | diffuse | C N A R H E M | Blue-grey fissile plates, 2–6 px leaves and 15–50 px lips, sharp edges with dull weathered tops; must not read as smooth slate. |
| `chalk` | Chalk | terrain | diffuse | C N A R H E M | Near-white powder face, faint bedding ghosts, tiny pinholes, almost no relief; roughness stays high but varies ±5%. |
| `basalt` | Basalt | terrain | diffuse | C N A R H E M | Dark blue-grey jointed mass, 18–44 px columns with cross-joints and 1–3 px bevels, fine vesicular grain, not a flat diagram. |
| `bedrock` | Bedrock | terrain | diffuse | C N A R H E M | Massive dark grey-brown domains 55–130 px, sparse terminating joints, worn mineral fabric; the stable deep-layer rock. |
| `gneiss` | Gneiss | terrain | diffuse | C N A R H E M | Folded pink/white quartz-feldspar ribbons with dark mica partings; visible folds, not straight stripes. |
| `granite` | Granite | terrain | diffuse | C N A R H E M | Interlocking 4–16 px feldspar/quartz/mica mosaic in grouped 20–45 px patches; speckled, not terrazzo blobs. |
| `pumice` | Pumice | terrain | diffuse | C N A R H E M | Pale grey-brown stretched vesicles 2–20 px, merged cavities, broken septa, high roughness; holes must read as depth, not black dots. |
| `obsidian` | Obsidian | terrain | diffuse | C N A R H E M | Near-black glassy body with 3–8 broad conchoidal scars, radius 22–75 px, sharp highlight rims, no complete target rings. |
| `salt` | Rock salt | terrain | diffuse | C N A R H E M | Translucent white-pink hopper crystals, 8–35 px distorted squares with stepped rims and sunken centres; clustered, not a uniform grid. |
| `copper_ore` | Copper ore | terrain | metallic | C N A R H E M | Dark host rock cut by 1–3 branching copper stringers 2–9 px wide with green alteration halos; conductor and oxide masks must agree with colour. |
| `iron` | Native iron | terrain | metallic | C N A R H E M | Dense blue-grey fractured metal masses, 8–35 px facets, dull oxide film in recesses; homogeneous metal with roughness variation. |
| `sulfur` | Sulfur | terrain | diffuse | C N A R H E M | Lemon-yellow granular bloom with small orthorhombic points and darker sulphur-stained crevices; powdery, not plastic. |
| `rust` | Rust | terrain | diffuse | C N A R H E M | Layered orange powder, red-brown scale and curled edges following an oxidation front; flaky relief, no clean metal. |
| `crystal` | Amethyst | terrain | diffuse | C N A R H E M | Violet quartz points in 2–5 partly buried pockets, 15–35% exposed, planar faces with 1–2 px worn arrises and internal zoning. |
| `ice` | Ice | terrain | translucent | C N A R H E M | Pale blue quiet sheets 45–130 px, sparse 1–3 px branching cracks, buried bubbles and frost fringes; no raised bubble beads. |
| `dirt` | Dirt | terrain | diffuse | C N A R H E M | Friable brown-black soil aggregates, root fibres and small voids; loose, matte, and clearly distinct from clay. |
| `algae` | Algae | terrain | diffuse | C N A R H E M | Interwoven moss-green filaments, 1–4 px strands along 15–70 px flow lines, dark wet channels and dried olive patches. |
| `slime` | Slime | terrain | diffuse | C N A R H E M | Connected glossy green lobes 15–60 px with necks, bubbles and wet highlights; viscous, not gravel with a green tint. |
| `water` | Water | particle | diffuse | C N | Low intersecting blue ripples with 2–4 wave trains and 18–85 px wavelengths, bright caustic crests, no tiled pavement. |
| `magma` | Magma | particle | diffuse | C N H E | Dark cooled crust broken over hot orange flow; glowing fissures, crust rafts and viscosity folds; emission confined to exposed melt. |
| `masonry` | Masonry | terrain | diffuse | C N A R H E M | Warm sand-coloured cut blocks with readable mortar bond, chipped arrises and soot near joints; man-made, regular but not sterile. |
| `glass` | Glass | terrain | translucent | C N A R H E M | Clear cyan-tinted flat pane, almost no relief, sparse fingerprints/scratch micro-normal and dust at edges; transmission near-uniform. |
| `uranium_ore` | Uranium ore | terrain | metallic | C N A R H E M | Dark fissure lobes with localized yellow-green secondary crust and a restrained emissive halo; radioactive but not a glowing lamp. |

Channel key: **C** colour/albedo, **N** normal, **A** AO, **R** roughness,
**H** height, **E** emissive mask, **M** material atlas
(metallic/anisotropy/transmittance/absorption). `water` and `magma` are particle
representations in the current pack, so they need colour and normal only; their
optical response comes from the material descriptor and particle optics.

## Selection rationale

- Sediment: five distinct depositional processes (beds, benches, fissile
  plates, powder, soil).
- Igneous/metamorphic: six distinct masses (joints, massive, folds, grains,
  vesicles, glass).
- Ore/metal: six distinct ownership patterns (stringers, native mass, crust,
  oxide, radioactive fissure, evaporite).
- Crystal/translucent: three optical models (faceted gem, absorbing ice, clear
  glass).
- Organic/fluid/built: six high-readability gameplay surfaces.

## Additional ported set

The 41 additions beyond the launch table are now in the same gate and pack:
aluminum, anhydrite, ash, autunite, azurite, breccia, brine, calcite,
carbon_dioxide, chlorine, clay, clear_quartz, coal, conglomerate, copper,
crude_oil, diamond, dolomite, emerald, fluorite, gypsum, hydrogen, iron_ore,
laterite, natural_gas, oxygen, pebbles, phosphorite, polluted_ice,
polluted_oxygen, polluted_water, regolith, ruby, sand, showcase_housing,
showcase_pipe_horizontal, showcase_pipe_vertical, snow, steam, tuff and
wolframite. The lighting-lab controls intentionally share the natural textures.

## Roster decision

The owner selected the full-port scope. The 25-material launch table remains the
first-tranche reference; the swap contract does not depend on roster size.
