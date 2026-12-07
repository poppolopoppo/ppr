# Material and element data contract

Paths in the authored column are pack-relative for pack files, Forge-relative
for `forge/` and `pprlib/`, and checkout-relative for `assets/`.

| Fact | Authored in | Documented in |
| --- | --- | --- |
| Asset key | `pack.toml` → `[assets.<key>]` | [Asset key](#asset-key) |
| Source path | `textures/*.toml` → `source` | [Source path](#source-path) |
| Role | `textures/*.toml` → `role` | [Role](#role) |
| Dimensions | `textures/*.dds` → DDS header | [Dimensions](#dimensions) |
| Channel layout | `forge/cook/arh.py` → `build` | [Channel layout](#channel-layout) |
| Height scale | `materials/*.toml` → `appearance.height_scale_m` | [Height scale](#height-scale) |
| Roughness semantics | `assets/shaders/grid_tiles.slang` → `terrainMaterialRoughness` | [Roughness semantics](#roughness-semantics) |
| Emissive mask | `forge pack` / `forge all` → authored and explicit selections | [Emissive mask](#emissive-mask) |
| Generation recipe | `forge/structure.py` → `FAMILY_OF` | [Generation recipe](#generation-recipe) |
| Seed | `forge generate --seed` → selection for the run | [Seed](#seed) |

For authoring commands, recovery and a runnable example, use the
[texture-authoring skill](../../../.opencode/skills/texture-authoring/SKILL.md).
For tooling setup, see [Operations](OPERATIONS.md).

### Asset key

The manifest registers `sim.element`, `sim.material`, and `image.texture` keys
and names their descriptor files. Elements own physical properties; materials
refer to an element and own appearance. `appearance.albedo_texture`,
`appearance.normal_texture`, and `appearance.surface_texture` refer to
registered texture keys. Reuse a registration when multiple materials share
the same map. A terrain surface registers as `arh_<stem>`, with `<stem>` taken
from the albedo's source basename without the extension.

### Source path

A texture descriptor has exactly three fields: `schema_version` (integer `1`),
`source`, and `role`. `source` is a contained, pack-relative `.dds` path. Forge
cooks and stages under `textures/` and requires distinct source basenames.
Use the [fixture descriptors](../tests/fixtures/pack/textures/) as templates.

### Role

`colour` is BC7 sRGB, `normal` is BC5 octahedral, and `surface` is linear BC7.
The descriptor determines the cook format.

### Dimensions

Read the installed extent from the DDS header. During authoring, the generated
surface planes must have matching extents; Forge checks them against AO.
Terrain generation uses `TEX_SIZE` in `forge/generation.py`; other generators
can produce different extents.

### Channel layout

The run supplies albedo and normal PNGs under `generated/textures/`. For ARH it
also supplies these single-frame, 8-bit inputs from the same run under
`generated/planes/<stem>/`:

| Plane | Input | Surface channel |
| --- | --- | --- |
| `ao.png` | Grayscale ambient occlusion | R |
| `roughness.png` | Grayscale roughness | G |
| `height.png` | Grayscale height | B |
| `emissive.png` | RGB emissive input | A, per the [mask selection](#emissive-mask) |

### Height scale

`appearance.height_scale_m` is the material's authored relief scale in metres.
The height plane provides normalized variation for mapped opaque terrain.
Liquid declarations may bind a surface map for diffuse AO, roughness and the
emission mask; liquid optical thickness comes from geometry.

### Roughness semantics

`appearance.roughness` is the authored reference value. With a usable surface
reference, Grid uses `saturate(authored roughness × green / reference green)`,
where the reference green comes from the cooked surface's tail mip. Otherwise
it uses the authored scalar. The generated mean in `report.json` is diagnostic;
Forge does not rewrite `appearance.roughness` or `appearance.color_rgba`.

### Emissive mask

`pack` and `all` enable the mask for `arh_crystal`, shared by the regular
crystal and the lighting showcase violet sculpture. `--mask-stem` selects
additional stems. Selected stems use the maximum RGB component of their
emissive plane as linear alpha; Forge rejects an entirely black selected mask.
Other surfaces pack opaque alpha. Grid applies the mask to eligible visible
authored emission only; thermal emission and transport are independent.

### Generation recipe

`FAMILY_OF` selects the synthesis family using the albedo source stem. The
family's procedural implementation lives in `pprlib/core.py`. Structural
inputs and calibration belong in `tools/texture-forge/authoring/`; generated
planes, cooked maps and receipts belong in the scratch run.

### Seed

The invocation selects the run seed. `generation.json` records it and, for
diffusion runs, the model weights digest and per-sample seeds. Keep the
receipt with the run so the image bytes can be traced to their inputs.
