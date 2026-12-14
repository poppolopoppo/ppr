# Phase 8 checkpoint — integrate and verify

> **Post-phase update (2026-12-08):** the final installed set is the full
> **66-texture** community port (264 DDS), not the 25-material fallback set
> described below. Final validation: 3 worlds, `--worldgen-acceptance` PASS,
> 66/66 gates, GPU captures and QA previews regenerated.


## What was done

Loaded the installed pack through the game’s existing path:

- `--validate-worldgen` for `frontier`, `hollows`, `lighting_showcase`.
- `--worldgen-preview` with GPU captures for `frontier` and
  `lighting_showcase`.
- `--worldgen-acceptance` for `frontier` (camera, seam edit, previews, two New
  Games).
- `--capture-frame` interactive frame captures.

## Evidence

### Definition validation (no GPU)

| world | result | prepared textures |
|---|---|---:|
| frontier | rc 0 | 224 |
| hollows | rc 0 | 224 |
| lighting_showcase | rc 0 | 234 |

### GPU preview

`--worldgen-preview --worldgen-gpu-output` produced `start`, `seam`, `surface`
and `texture` PPM captures for both worlds. The images show the installed
masonry/brick, warm sandstone, dark rock, water/ice and emissive crystal
materials on real terrain tiles. The `surface`/`texture` views show readable
brick faces, recessed mortar and bevels, with no obvious inverted lighting.

The preview process aborts at shutdown after writing the captures
(`m_liveDeviceCount == 0`); recorded in `kb/problems.md`. `--capture-frame` and
`--worldgen-acceptance` exit cleanly.

### Interactive acceptance

`--worldgen-acceptance` returned **rc 0** after phases 1–5, including camera
movement, seam edit, previews and two New Games. No texture-load or content
validation failure was reported.

### Encoding/orientation checks

- BC5 octahedral decode of the installed sandstone normal vs source: mean
  `(-0.003, -0.003, 0.979)`, angular mean error **0.76°**.
- ARH channel correlations on sandstone: AO 0.985, roughness 0.969, height
  0.999.
- Crystal emissive alpha corr 0.9996; copper metallic corr 0.9999.
- All 100 checkpoint DDS are 256² with 9 mips and the correct DXGI role;
  the final port installs 264/264 at the same layout.

## What works

- All three worlds load and prepare the installed textures.
- The GPU preview displays the materials on the real terrain, including the
  brick wall, warm sediment, dark rock, water and emissive crystals.
- The swap-contract DDS names and descriptors load with no code changes.
- Albedo colour space (BC7 sRGB), ARH/MAT linearity, normal BC5 conversion and
  ARH/MAT channel order verify numerically.

## What looks wrong / needs rework

- `salt` reads as pale granular noise, not hopper crystals.
- `crystal` and `uranium_ore` use large, flat polygon pockets; facets are weak.
- `obsidian` is very dark with faint arcs; the glassy fracture does not read at
  game distance.
- `magma` has weak crust/glow contrast; the hot fissures are small.
- `bedrock` reads as rounded cells rather than massive long faces.
- `pumice` vesicles are soft and can read as foam.
- `gneiss` and `basalt` are regular; the eye can lock onto the repeat.
- `glass` is intentionally flat; it will need a prop/edge treatment outside the
  tile to read as a pane.
- Default game camera/lighting is dark, so the frame capture is not a substitute
  for a lit material turntable.

## Next step

Write the final report with the weak-material list, provenance, and the
Material Maker exporter caveat.