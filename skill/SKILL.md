---
name: ppr-material-generation
description: Generate stylized PPR PBR materials from the Material Maker technique KB, render them, run the quality gates, and export them under the swap contract.
---

# PPR material generation

Use this skill when generating or revising a stylized PPR material. The KB is the
authority for techniques; `tools/texture-forge` is the authority for packing,
compression and the engine contract.

Read first:

1. `kb/needs.md` — the material brief and target channels.
2. `kb/conventions.md` — extent, period, roles, channel packing, normal/tint rules.
3. `kb/index.md` — choose 3–5 cards.
4. `kb/nodes.md` — verify every node type and parameter name.

Community `.ptex` files are **read-only reference**. Never render or export a
community graph. Only graphs we compose ourselves may be rendered.

## 1. Decompose the brief

Turn the one-line brief into a layer plan and a channel plan:

- **macro** — silhouette, beds, joints, folds, large cavities.
- **mid** — clasts, pores, plates, grain clusters, mortar.
- **micro** — grain, scratches, frost, dust; keep it below ~10% of height.
- **colour** — 3–5 stop ramp or phase colours.
- **masks** — cavities, exposed conductor, emission footprint, frost/bubbles.

Assign each layer to a channel. Height is the substrate; normal, AO and roughness
derive from it. Albedo is intrinsic colour. Metallic/emission are masks.

## 2. Retrieve cards

Pick 3–5 cards from `kb/index.md`, normally:

- one structure card (`bedded-sediment`, `jointed-columnar-rock`, `brick-bond`, ...),
- one height/relief card (`height-first-stack`, `multi-scale-fbm`, `domain-warp`),
- one colour card (`gradient-map-coloring`),
- one channel card (`cavity-ao`, `roughness-from-mask`, `metal-mask`, `emissive-mask`),
- one finish card (`edge-wear`, `painterly-kuwahara`, `hard-edge-posterize`).

Prefer cards with `validated: true`. If a card is false, either validate it first
or use a validated neighbour and record the substitution.

## 3. Build height-first

Build in this order:

1. periodic macro source (`fbm2`/`fbm3`/`voronoi2`/`bricks3`/`shape`),
2. mid structure (blend2, warp, tones_step, bevel),
3. micro detail (fbm4/noise, small bevel),
4. final height node,
5. colour ramp (`colorize`/`adjust_hsv`),
6. derived normal (`normal_map2`), AO (`occlusion2`/`hbao`), roughness (`tones`),
7. masks for metal/emission/transmission.

Use `warp`/`multi_warp` with periodic fields. Check the height sign once; the
corpus often inserts `invert` before the height port. Do not use independent
noise for each channel.

Minimal graph template: `kb/card_graphs/height-first-stack.ptex`.

## 4. Render our graph

Material Maker 1.8 native CLI, absolute paths, no GUI interaction:

```bash
MM=/home/bek/Apps/material_maker_1_8_linux/material_maker.x86_64
out=/absolute/path/to/export/<stem>
mkdir -p "$out"
timeout 240 env DISPLAY=:0 "$MM" --audio-driver Dummy \
  --export-material --target Blender -o "$out" /absolute/path/to/<stem>.ptex
```

The exporter may hang after writing the maps; stop it after all expected files
exist. It writes `<stem>_albedo.png`, `_normal.png`, `_rough.exr`, `_displace.exr`,
`_occlusion.exr`, and optionally `_metal.exr`. Multiple `.ptex` inputs can be
passed in one invocation; keep the output directory absolute.

Our graph container must have a **numeric `name`** or non-empty `export_paths`.
A non-numeric name with empty `export_paths` crashes the exporter. This is logged
in `kb/problems.md`.

## 5. Validate and make a contact sheet

Run the gates on the exported map directory:

```bash
python skill/gates/run_gates.py --stem <stem> --maps-dir <out> --out-dir <out>/gates
```

This runs:

- `check_tiling.py` — wrap seam ratio (threshold 2.5).
- `check_channels.py` — albedo variation, normal unit length ≥ 0.98, roughness
  non-constant and ≤5% clipping, AO not black/flat, height not flat, emission
  coverage.
- `contact_sheet.py` — plane and sphere under key/fill/rim lights.

Inspect `gates/contact_sheet.png` and `gates/gates.json`. A passing numeric gate
does not prove the look; the contact sheet must show the intended effect.

For glass/ice, pass `--allow-flat` only when the flat channel is intentional.

## 6. Pack and compress with Forge

Map the Material Maker exports to Forge's inputs as documented in
`kb/conventions.md`:

- albedo → `generated/textures/<stem>.png`
- normal → `generated/textures/<stem>_normal.png`
- rough → `generated/planes/<stem>/roughness.png`
- displace → `generated/planes/<stem>/height.png`
- occlusion → `generated/planes/<stem>/ao.png`
- metal (optional) → `generated/planes/<stem>/metallic.png`
- emission (optional) → `generated/planes/<stem>/emissive.png`

Convert EXR to 8-bit linear PNG with gAMA 1.0 and no sRGB chunk. Albedo stays
sRGB; normal stays linear. Then use Forge `pack`, `cook` and `validate`; see
`tools/texture-forge/docs/ADDING-A-MATERIAL.md` and the `texture-authoring`
skill. Forge converts the RGB tangent normal to PPR's BC5 octahedral layout; do
not pre-convert it.

## 7. Iterate

Iterate in this order:

1. seed and scalar parameters (scale, amount, width, radius),
2. blend order and mask shape,
3. add/remove a node or change the structure family.

Do not tune the normal/AO/roughness independently of height. Do not solve a seam
by mirroring, cloning border rows, or a border blend. Do not paint AO into
albedo. Do not make roughness a copy of albedo.

## 8. Acceptance

A material is complete when:

- every channel in `kb/needs.md` exists and is non-degenerate;
- `run_gates.py` passes (or an explicit, documented exception);
- the contact sheet reads at 128 and 64 px;
- the 3×3 repeat has no visible seam;
- the material is packed/cooked through Forge and loads through the game's
  existing material path;
- weak/uncertain results are named in the final report.
