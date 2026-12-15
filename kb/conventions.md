# Texture and material conventions

This file records what the game and Texture Forge **actually** require. Values are
taken from `assets/worldgen/default/`, `game/colony/content/Content.*`,
`assets/shaders/grid_tiles.slang`, and `tools/texture-forge/`. Anything not
verified from those sources is marked **UNVERIFIED** and must be checked in
Phase 8.

## Where materials live

- Pack root: `assets/worldgen/default/`.
- Material descriptors: `materials/asset-material_<stem>.toml`.
- Element descriptors: `elements/asset-element_<stem>.toml`.
- Texture descriptors: `textures/asset-texture_<kind>_textures_<stem>_png.toml`.
- Pack registrations: `pack.toml` under `[assets.<key>]`.
- Cooked textures: `textures/<stem>.dds` (colour), `textures/<stem>_normal.dds`,
  `textures/arh_<stem>.dds`, `textures/mat_<stem>.dds`.

The albedo basename defines the stem. The surface texture must be registered as
`arh_<stem>` and the optional material atlas as `mat_<stem>`.

## Standard tile contract

| Fact | Value | Source |
|---|---|---|
| Standard extent | **256 × 256** | `TEX_SIZE` in `forge/generation.py`; installed DDS headers |
| World period | **4.0 m** | `texture_period_m = 4.0` in material descriptors |
| Texel density | **64 px/m** | 256 / 4.0 |
| Mip chain | Full chain to 1×1 | `TextureForgeMips.cpp` |
| Sampling | `stochastic` by default, `repeat` optional | `Content.cppm` enum and defaults |
| Seams | Toroidal/wrap; 3×3 repeat must be seamless | `sobel_wrap`, Forge gates |
| Backgrounds | Larger, background-specific | `BACKGROUND_SIZE` exception |
| Service-bay pipes | 2/3 m period exception | `showcase_pipe_*` descriptors |

A Material Maker graph is authored as a seamless 4 m tile. Export at 2048² is
acceptable; downsample to 256² with wrap-aware area/Lanczos resampling. Do not
mirror, clone border rows, or use a border blend to fake tiling.

## Roles and formats

| Role | DDS encoding | Colour space | Game use |
|---|---|---|---|
| `colour` | BC7 sRGB | sRGB | Albedo / base colour |
| `normal` | BC5 (RGTC2) octahedral | linear | Tangent-space normal |
| `surface` (`arh_`) | BC7 linear, RGBA | linear | AO, roughness, height, emissive mask |
| `material` (`mat_`) | BC7 linear, RGBA | linear | Metallic, anisotropy, transmittance, absorption |

Forge's native encoder takes an **RGBA8 PNG**. For `normal`, the input must be a
standard RGB tangent-space normal map. The encoder decodes RGB to unit vectors
and writes **upper-hemisphere octahedral R/G** into BC5; do not pre-octahedralise
the PNG and do not drop the blue channel before Forge. The engine reconstructs
Z with `decodeOctNormal`.

## Channel packing

`arh_<stem>.dds` (linear):

| Channel | Meaning | Default / note |
|---|---|---|
| R | Ambient occlusion | White (1.0) = unoccluded; cavity darker |
| G | Roughness | Relative finish; runtime divides by surface tail mean |
| B | Height | Normalised relief; `height_scale_m` sets metres |
| A | Emissive mask | White = unmasked opaque; selected emitters use max(R,G,B) of the emissive plane |

`mat_<stem>.dds` (linear, optional):

| Channel | Meaning | Opaque default |
|---|---|---|
| R | Metallic | Authored material metallic; spatial ownership may override |
| G | Anisotropy | 0 |
| B | Transmittance | 1 |
| A | Absorption | 0 |

The shader applies the material map only to terrain rendering; a missing map uses
the neutral fallback. The authored scalars remain the reference. The exact
defaults above come from the Astra channel contract and are **UNVERIFIED** against
a decoded installed map; Phase 8 checks this.

## Albedo and tint

The runtime computes `linear(tint) * sampled albedo`, where `tint` is
`appearance.color_rgba` and the albedo is sampled from the colour texture
(`grid_tiles.slang::normalizeVisibleAlbedo`). A Material Maker albedo already
contains its own colour, so multiplying by a coloured tint would double-tint it.

**Placeholder decision:** the 66 placeholder material descriptors set
`color_rgba = "FFFFFFFF"` and carry colour in the albedo map. This is a content
change, not a code change. A future hand-authored map can restore a tint and
normalise its albedo; the swap contract only requires the filename/layout to stay
stable.

## Albedo authoring rules

- Intrinsic reflectance only: no baked highlights, no black cavity ink, no light.
- Keep mid-frequency value structure; the runtime lighting supplies the shading.
- Colour must survive BC7 sRGB and 64/32 px review.
- Palette consistency with `docs/PPR.png`: warm sediment, cool blue water, violet
  crystals, near-black carbon, restrained industrial metal.
- For emissive materials, albedo stays the unlit surface colour; emission lives
  in the descriptor RGB/strength and the ARH alpha mask.

## Normal authoring rules

- Tangent-space RGB, +Z out of the surface.
- Forge converts RGB → unit vector → upper-hemisphere octahedral BC5.
- Encode as `N * 0.5 + 0.5`; no sRGB chunk.
- Preserve the Material Maker normal orientation. Do **not** flip green unless a
  real in-game capture proves the convention is inverted.
- The engine's tangent basis is `bitangent = cross(normal, tangent) * tangent.w`
  (`mesh_bindless.slang`), and normals are decoded directly without a Y flip
  (`grid_tiles.slang::decodeStoredNormal`). The resulting green-axis convention is
  **UNVERIFIED** until the Phase 8 sphere/tile capture.

## Roughness, AO, height

- Roughness is a **relative** field: `effective = saturate(authored × G / tail G)`.
  It must be non-constant and must not clip. `appearance.roughness` is the authored
  reference, not the map mean.
- AO is relative cavity obstruction, not absolute darkness. Flat controls are
  white. The ARH packer accepts a grayscale single-frame 8-bit PNG with gAMA 1.0
  and no sRGB chunk.
- Height is a normalised 8-bit scalar. The **same** final height feeds the packed
  B channel and the wrap-Sobel normal. `height_scale_m` is the metres of relief.
- Avoid min–max stretching flat panes, glass, gas, or quiet ice. Preserve the
  authored amplitude.

## Material Maker → Forge map mapping

Material Maker Blender-target export produces:

| Export file | Forge destination |
|---|---|
| `<stem>_albedo.png` | `generated/textures/<stem>.png` (colour) |
| `<stem>_normal.png` | `generated/textures/<stem>_normal.png` (normal) |
| `<stem>_rough.exr` | `generated/planes/<stem>/roughness.png` (ARH.G) |
| `<stem>_displace.exr` | `generated/planes/<stem>/height.png` (ARH.B) |
| `<stem>_occlusion.exr` | `generated/planes/<stem>/ao.png` (ARH.R) |
| `<stem>_metal.exr` (if present) | `generated/planes/<stem>/metallic.png` (MAT.R) |
| emission node / `_emission.exr` (if present) | `generated/planes/<stem>/emissive.png` (ARH.A mask) |

EXR is linear. Convert to 8-bit linear PNG with gAMA 1.0 and no sRGB chunk.
Albedo/normal PNGs stay 8-bit; albedo is sRGB, normal is linear.

For terrain materials without an emission graph, write an opaque white emissive
plane. For non-emitters, ARH.A stays white (neutral) and the descriptor emissive
RGB is zero. For selected emitters, write the spatial mask into ARH.A and the
descriptor emissive RGB/strength.

## Material Maker source conventions

- `.ptex` is JSON: `nodes`, `connections`, `parameters`, `node_position`, and
  optional `type: graph` / subgraphs. It is read for technique extraction; it is
  **not** rendered or exported as a community asset.
- `type: shader` nodes embed GLSL; cards must describe intent, not copy shader
  code.
- Exports are 2048² by default. The graph's output node determines which maps are
  produced; not every graph has metallic or emission.
- Use only nodes verified from Material Maker's own definitions or the MCP node
  catalog. Never invent a node name or parameter.

## Swap contract

For each material in `kb/needs.md`:

1. Stable material id = existing pack stem (for example `basalt`).
2. Stable files in `assets/worldgen/default/textures/`:
   `<stem>.dds`, `<stem>_normal.dds`, `arh_<stem>.dds`, and `mat_<stem>.dds`
   where the material uses a material atlas.
3. Stable descriptor keys in `materials/asset-material_<stem>.toml`.
4. Replace a file with a same-named asset of the same layout and colour space;
   no code changes.
5. `materials.manifest.json` records `placeholder: true` and the source graph,
   seed, and export hashes.

Particle materials (`water`, `magma`) use only colour and normal in their
descriptors; their optics come from the descriptor and particle path. The
installed pack also carries `arh_water`/`mat_water` and `arh_magma`/`mat_magma`
because the showcase materials share those registrations.

## Assumptions and verification status

| Assumption | Status | Evidence |
|---|---|---|
| Green-axis normal orientation matches the engine | **VERIFIED** | BC5 octahedral decode vs source: mean normal `(-0.003,-0.003,0.979)`, angular mean error **0.76°**; engine decodes directly; GPU preview shows no inverted bevels. No green flip. |
| Opaque MAT defaults are `(authored,0,1,0)` | UNVERIFIED | The generated MAT maps author these values explicitly; no decoded reference map comparison was made. |
| White tint + coloured albedo is acceptable for placeholders | **IMPLEMENTED** | 66 descriptors set white RGB (particle alpha preserved); GPU preview shows the intended colours. |
| Material Maker roughness EXR is linear relative finish | **APPLICABLE** | EXR maps are read as linear scalars; all 66 roughness gates pass. |
| 2048→256 downsample preserves seam and relief | **NOT APPLICABLE** | Maps are rendered at 256²; no downsample. |
| Material Maker CLI can render our graphs in batch | **RESOLVED** | Patched 1.8 Linux source; see `kb/problems.md` and `tools/material-maker/`. |
