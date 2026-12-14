# Retake review — 20 natural materials

Read-only review produced by a GPT-6.2 Sol lane on 2026-12-08. A second
community-casting pass replaced the rejected authored maps: all 20 targets now
use CC0 community primaries with donor channel blends or spatial masks. See
`kb/retake-list.md` for the installed result. The reviewer
inspected the current source previews, per-material gate close-ups, the 66-set
contact sheet, the installed channel sheets, the mapping/manifest/credits, and
the parsed local catalog. No files were changed and no exports were run.

## Diagnosis

The port often preserved the source’s **shape language** while changing its
colour: plate seams became oxide seams, trench timbers became “gneiss” bands,
and a diamond-shaped checker became “ruby.” These cues survive desaturation,
seed changes, and even replacement of several PBR channels. The opposite
failure is visible on calcite and emerald: suppressing the source relief
removed some unwanted cues but left a generic mottled surface, not a mineral
habit. The gates establish map integrity, not material identity. Approve the
natural structure in grayscale height and under moving light **before** grading
the palette.

## Retake matrix

| Target | Current source preview → installed problem | Recommended CC0 primary | Optional donor or blend | Confidence | Natural read |
|---|---|---|---|---|---|
| `anhydrite` | `1112`: concrete pours and spalls → dark scored courses and repeated impact-like pits | Author | — | High | Dense blue-gray evaporite with pale cleavage steps |
| `calcite` | `1934`: square white tiles with decorated corners → most obvious tile cues recede, but the result is soft gray mottling with no cleavage | Author | `177 White Marble`, albedo modulation only | High | Milky honey-white rhombohedral cleavage |
| `gypsum` | `951`: plaster over red brick → pale patches still expose horizontal brick courses, especially in rim light | Author | — | High | Satin-spar fibers with occasional selenite blades |
| `breccia` | `969`: red brick chips and slab debris → recognizable terracotta fragments in a dirt-like bed | `742 Chipped Ground Stones Stylised`, **clast branch only** | Author the cement matrix | Med–high | Angular, unsorted fragments locked in natural cement |
| `gneiss` | `1115`: timber trench lining → straight uprights, horizontal board ends and brown grain | Author; start from local folded-ribbon reference | — | High | Folded light quartz–feldspar and dark mica bands |
| `tuff` | `828`: faceted barnacle mouths → repeated raised olive rings with deep central holes | Author | `213 Rock`, high-pass microrelief only | Medium | Compacted ash with sparse flattened pumice lenses |
| `aluminum` | `1113`: corrugated scrap sheets → desaturation leaves alternating ribbed rectangles and large sheet joins | Author | — | High for ore; art decision if native metal is required | Bauxite: earthy pisolites in an ochre-red matrix |
| `copper` | `872`: embossed gold coins and red gems → mustard-gold discs, stamped rims and red props survive | Author | `983 Pyrite vein`, vein placement only | Medium | Branching red-copper seams, sparse brown/green patina |
| `iron_ore` | `118`: spaceship panel kit → black/gray rectangular modules and small ochre inserts | Author | — | High | Hematite-rich iron formation, gray and red-brown |
| `wolframite` | `126`: neon-edged alien mesh → subdued colour, but black interlocking cells and deep grooves remain | Author | — | High | Dark striated blades in pale vein quartz |
| `autunite` | `1187`: moss, cyan mineral sprays and pink flecks → teal/purple fibrous noise, no readable yellow-green plates | Author | `1106 Sulfur crystals`, cluster placement only | Med–high | Yellow-green stacks of thin square mica-like plates |
| `rust` | `1108`: turquoise painted metal plates → orange-brown plate/brick grid even after oxide blend | `769 Rust_01`, rebuilt height and AO | Author stepped crust; `216 Solid Rust` is an alternate base | High | Seam-free iron-oxide scale and powder |
| `diamond` | `426`: concentric inscribed pedestal → desaturation leaves rims, inlays and a repeated triangle emblem | Author | — | High | Sparse rough octahedra in weathered kimberlite |
| `emerald` | `1664`: green carved-looking jade plates → installed normal is effectively flat and albedo olive-mottled; no prism faces | Author | `998 Kryptonite`, isolated prism prototype only | Med–high | Deep-green hexagonal beryl in mica schist |
| `fluorite` | `419`: architectural rosette → orange petals, concentric trim and masonry remain | Author | `131 Purple Crystals`, facet/pocket reference only | High | Zoned purple-green cubic crystals |
| `ruby` | `1654`: black/white diamond-symbol checker → red checker on the plane; no natural corundum faces | Author | — | High | Short wine-red hexagonal corundum in marble |
| `salt` | `1119`: pointed icy scree; `950` adds stone tiling → silvery angular relief with obvious straight cross-seams, no recessed growth steps | Author | — | High | White halite with nested square hopper terraces |
| `pebbles` | `405`: sand ripples with starfish and shells → same beach scene in the port; stones are incidental | Author pebble scatter | `988 Wet coastal sand`, isolated stone branch only if clean | Med–high | Closely packed, water-rounded mixed river gravel |
| `magma` | `165`: round black crust islands in yellow melt → natural lava read survives, but the port is busy and more cellular than flowing | **Keep `165 Stylized Lava Ground`**; audition **`444 Stylized flowing lava`** | Prefer `444` alone for a flow retake | High | Ropy basalt skin with exposed hot seams |
| `polluted_ice` | `2008`: dry polygonal clay → green-gray plates, black open cracks and strong granular normals | `514 Iceberg`, edited variant | Author sediment, bubbles and frost masks | High | Blue-gray ice with dirt visibly *inside* the ice |

## License blocks

- `491 Sandy Stylized Rocks` is **CC-BY-SA** and ineligible, even as a pebble donor.
- `1535 Fantasy Ice/Crystal` is **UNKNOWN** in harvest credits and **CC-BY** in the catalog; reject.
- `1095 Gravel`, `1341 pebbles`, `1259 Copper`, `1279 Rock Salt Bricks` are CC-BY; reject.
- Catalog-only CC0 leads `478 Pebbles`, `477 Loose Rocks`, `1096 Stylized scree rocks`, `1538 Stylized Scree V2`, `765 Copper_01`, `1241 Realistic Rust` lack local preview/parsed evidence. Investigate, but do not adopt by title.

## Per-target art direction

Sizes are pixels on the 256² authoring tile; enlarge the signature above the
microtexture so it survives 64/32 px review. Roughness numbers are starting
effective art targets, not raw ARH values. Author height first, derive normal
and shallow cavity AO from that height, and keep baked illumination out of
albedo.

- **Anhydrite — massive evaporite.** Slate-lilac → cool gray → ivory. Tileable,
  low-frequency warped beds 25–70 px wide, broken by 7–20 px angular, low
  cleavage steps. Add 2–4 px fine granular variation. Low relief, roughness
  .55–.72. No circular spalls, poured courses or chalky plaster.
- **Calcite — milky vein spar.** Honey gray → ivory → milky white. Scatter
  12–40 px skewed rhombs with two or three shallow planar levels and occasional
  2–4 px cleavage steps. Use `177` at 15% albedo only after neutralizing its
  blue cast; height/normal/roughness/AO come from the authored graph. Faces
  .22–.38, fractured edges .45–.58. No polished slab, grout or marble-style
  continuous long veins.
- **Gypsum — satin spar with selenite.** Warm ivory, pearl gray and faint straw.
  Directional warp over stretched fbm for 20–60 px fibrous bundles, with 2–4 px
  subdued fibers; scatter a few 12–35 px translucent blades. Low parallel
  relief; .30–.48 on blades, .62–.78 on the chalky host. No brick, trowel
  islands or sparkly uniform noise.
- **Breccia — fault breccia.** Gray/tan cement with cool slate, buff and
  occasional iron-red stone. Use irregular 10–45 px pieces plus 3–8 px chips.
  Cover 50–70% with partly buried angular clasts, avoiding size sorting and
  floating rubble. Use `742` shape height inside the clast mask, zero source
  albedo/normal/AO; give the authored matrix its own fine grain. Modest
  differential relief; .65–.85.
- **Gneiss — folded banded outcrop.** Cream/pink feldspar and pearl quartz
  against charcoal mica. The local gneiss fallback close-up is a better natural
  starting point; push its fine waviness into asymmetric visible folds. Use the
  folded-ribbon recipe: 3–5 main bands/groups, ribbon widths 4–14 px, fold
  excursions 18–45 px, dark partings 2–4 px, independent 2–4 px mineral grain.
  Low correlated relief, .50–.72; no upright timbers or straight stripes.
- **Tuff — welded ash-flow tuff.** Warm ash gray/tan, muted pink, sparse
  charcoal lithics. Warped fbm ash plus 5–22 px flattened pumice lenses and
  3–9 px angular fragments. Add fine pits as negative relief, not raised lips.
  Optional `213` high-pass at 10% of micro-height amplitude, zero other
  channels. Shallow relief, .74–.90; no barnacle cups.
- **Aluminum — bauxite by default.** Natural aluminum ore is not native
  aluminum. Cream-tan host, brick-red/ochre oxide and 5–17 px rounded
  pisolites; mask a few broken sections with faint concentric rims. Granular
  2–4 px matrix, modest relief, .72–.90, metallic zero. If native aluminum is
  intended, use sparse irregular silvery intergrowths in mineral host. Confirm
  the concept before art lock.
- **Copper — native copper in basalt.** Dark gray host with red-brown copper,
  reddish metallic high points and sparse muted malachite/tarnish. Thin,
  branching or merging 3–9 px seams over 25–90 px paths; occasional 7–18 px
  nuggets. Use `983` as an occupancy donor only; replace its blue facets and
  orange host. Fresh copper .28–.45, tarnish/host .60–.82; metal only on exposed
  native copper. No gold discs or overall green paint.
- **Iron ore — hematite-rich banded iron formation.** Charcoal/specular gray,
  deep red-brown and muted chert. Warp 8–30 px unequal bands gently; add 3–8 px
  platy chips and 2–4 px grain. Low stepped relief; granular/chert .58–.80,
  compact specular patches .32–.50. Avoid a full metallic mask; no orthogonal
  modules.
- **Wolframite — bladed wolframite in vein quartz.** Near-black brown blades and
  milky gray host. Scatter 10–35 px long, 4–10 px wide off-axis prisms, with
  restrained 2–3 px lengthwise striations. Planar blade relief, .30–.49 faces
  and .52–.72 host. Localized submetallic response, no uniform metal or
  connected dark honeycomb.
- **Autunite — tabular secondary mineral.** Buff-gray host, chartreuse →
  citron → pale straw on rims. Place 3–7 clusters of overlapping 6–18 px square,
  thin off-axis plates; use `1106` only for patch distribution, not lump height.
  Shallow overlapping terraces, .28–.48 plates and .60–.75 host. No moss, cyan
  sprays or visible self-emission; fluorescence under UV is not ambient glow.
- **Rust — natural goethite/hematite crust.** Umber → iron red → ochre. Use
  `769` for 70% of base albedo with a 30% authored tonal ramp; zero imported
  H/N/AO or metallic. Warp and threshold fbm into irregular 10–40 px
  overlapping scales, chip rims with 2–5 px detail, derive normals/AO. .72–.95
  powder, .50–.65 compact crust. No coating flakes that expose painted or
  brushed steel.
- **Diamond — rough octahedra in kimberlite.** Dark cool host, nearly colourless
  ice-gray crystal faces with minimal tint. Sparse 12–34 px octahedral
  projections with triangular planar facets, occasional rounded dissolution
  edges and darker 2–5 px internal inclusions. Low facet roughness .10–.23,
  host .65–.82. No brilliant cut, radial emblem, additive sparkle or field-wide
  pattern.
- **Emerald — rough beryl in mica schist.** Deep emerald to pale beryl-green
  against charcoal gray or cream. Rebuild prism placements as hexagonal,
  flat-ended 10–35 px prisms in sparse pockets; subdued 2–4 px internal zoning
  in colour, not height. Faces .18–.35, host .60–.78. No jade waves,
  rectangular neon towers or emission.
- **Fluorite — zoned cubes on pale matrix.** Smoky violet → lilac → subdued
  mint, with gray host. Scatter 10–32 px cubes in a few pockets, projecting
  two/three coherent planes per block. Add 3–6 px inset bands to the
  colour/optical mask, not deep cuts in height. Facets .16–.31, host .55–.75.
  No rosettes, stained glass or a laid grid.
- **Ruby — uncut corundum in marble.** Burgundy → crimson → restrained dusty
  pink in off-white host. Embed 10–26 px short hexagonal barrels with slightly
  tapered sides, flat terminations and sparse 2–4 px growth lines. Faces
  .22–.40, host .55–.72. No checker, diamond silhouette, cabochon or white
  star.
- **Salt — hopper halite.** Milky white → cool clear gray, with faint beige
  brine stains. Rotated square distance fields, stepped tones and scatter to
  build 10–30 px cubes with 2–4 inward-descending steps; jitter scale and
  burial, then add 2–4 px bloom. .18–.32 terraces, .52–.70 powder. Keep AO
  localized inside recesses; no metallic glints, scree points or cross-tile
  grout.
- **Pebbles — washed stream gravel.** Muted gray, warm buff, brown and a few
  cool slate clasts. Scatter several irregular ellipse/rounded-stone profiles.
  Mix 5–18 px pebbles and occasional 20–26 px ones, pack to about 75–85%, vary
  burial and rotate independently. Smooth crowns, soft contact relief, .48–.68
  on stones and .75–.88 fines. No parallel ripples, shells, moss outlining every
  pocket, or paved spacing. On particles the read must come from colour and
  normal alone.
- **Magma — active basaltic flow.** Compare `165` without the `1534` blend
  against `444` standalone. Use 30–90 px ropy folds, 3–10 px stretched
  fissures, subdued fine crust breakup. Keep charcoal crust matte (.65–.85);
  melt smoother (.28–.45), deep red → orange and tiny yellow cores. Mask
  emission to exposed melt. Judge the particle separately: the install’s
  particle descriptor samples colour/normal, so a showcase ARH mask cannot by
  itself fix the particle read.
- **Polluted ice — sediment-bearing lake/glacier ice.** Cool blue-gray → milky
  frost, with taupe/olive silt. Start from `514` with 60% ice base / 40% authored
  albedo modulation, compress its transferred macro-height amplitude to 25–35%.
  Add 18–60 px blurred suspended sediment wisps and 2–5 px bubbles in
  colour/absorption, not raised height. Use .10–.25 clear ice, .32–.50 frosted
  zones, near-white AO except at actual cavities; reduce transmission within
  inclusions. No continuous black polygon network, bare dirt, or all-over
  blue/green tint.

## Do not use

- **Built structure, even recoloured:** `1112` concrete courses; `1934`
  decorated tiles; `951` plaster over brick; `969` brick/slab debris; `1115`
  trench timber; `1113` corrugated scrap; `118` modular space panels; `1108`
  plated seams; `426` inscribed pedestal; `419` masonry rosette. Never carry
  their structural height or normal to the retake. Drop salt’s `950` secondary:
  its preview is a rectangular stone-tile assembly.
- **Wrong natural habit or wrong surface context:** `828` barnacle mouths;
  `872` stamped coins and red gems; `126` sci-fi honeycomb; `1187` moss/crystal
  sprays; `1664` jade with no emergent prism; `1654` graphic checker; `1119`
  pointed icy scree; `405` starfish/shell beach; `2008` clay desiccation.
  `165` is the exception: still a defensible lava source.
- **Misleading near-matches:** `776 Crystal` is an unlit flare and had an export
  failure; `777 Ruby` is an unlit star cabochon, not raw corundum. `1918` and
  `1919` are blue geometric raymarch demos without parsed PBR channels.

## Priority

1. **Highest-confidence replacements:** `rust` → `769` with fresh crust relief;
   `polluted_ice` → `514` with inclusion masks; `gneiss` → authored ribbon
   direction; `breccia` → `742` clast branch with new cement; `pebbles` → clean
   authored river scatter.
2. **Remove conspicuous man-made reads next:** `diamond`, `fluorite`, `ruby`,
   `copper`, `aluminum`, `iron_ore`, `gypsum`, `anhydrite`, `calcite`.
3. **Finish the mineral habits:** `wolframite`, `autunite`, `emerald`, `salt`,
   `tuff`; keep the habit visible at 64/32 px. Keep `magma` last: `444` is the
   strongest optional full-graph replacement.
4. **No credible locally verified species-specific CC0 sample:** `anhydrite`,
   `calcite`, `gypsum`, `gneiss`, `tuff`, `aluminum`, `copper`, `iron_ore`,
   `wolframite`, `autunite`, `diamond`, `emerald`, `fluorite`, `ruby`, `salt`.
   `Breccia` and `pebbles` have shape donors, not verified finished aggregates.
   `Rust` and `polluted_ice` have good natural bases that still need authored
   structure or inclusions.
