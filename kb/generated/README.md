# Generated placeholder materials

25 materials from `kb/needs.md`, rendered by `kb/tools/stylized_materials.py` and
packed by Forge. Each directory contains:

- `<id>_albedo.png` — sRGB colour.
- `<id>_normal.png` — RGB tangent normal (Forge converts to BC5 octahedral).
- `<id>_roughness.png`, `<id>_height.png`, `<id>_ao.png`,
  `<id>_metallic.png`, `<id>_transmittance.png`, `<id>_absorption.png` — linear.
- `<id>_emissive.png` — sRGB emissive colour (ARH alpha mask is its max channel).
- `material.json` — family, palette, parameters, recipe card, renderer.
- `<id>.ptex` — closest verified Material Maker recipe graph (composition
  reference; the maps above were rendered by the fallback renderer).
- `contact_sheet.png` — plane and sphere under key/fill/rim lights.
- `gates.json` — tiling and channel gate result.

The Material Maker native exporter was unstable on this host; see
`kb/problems.md`. The fallback renderer implements the same card operations
directly. It is not a claim that Material Maker rendered these maps.

All 25 pass `skill/gates/run_gates.py`. `glass` is run with `--allow-flat`
because a clear pane intentionally has constant height/roughness/AO.
