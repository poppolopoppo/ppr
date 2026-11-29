# Adding a material

Start with a final-schema scratch pack. For each texture, register an
`image.texture` key in `pack.toml` and point that key at a descriptor. A texture
descriptor has exactly three fields:

```toml
schema_version = 1
source = "textures/stone.dds"
role = "colour"
```

- `schema_version`: integer `1`.
- `source`: contained, pack-relative `.dds` path. Use `textures/<name>.dds` to
  match the cook and publication layout, with a unique basename per registration.
- `role`: `colour` (BC7 sRGB), `normal` (BC5 octahedral), or `surface` (linear BC7).

Set the material's `appearance.albedo_texture`, `normal_texture` and
`surface_texture` to their registered keys. Forge takes the terrain stem from
the albedo **source** basename: `textures/stone.dds` gives `stone`. The normal
uses its own registered basename. Register the packed map under `arh_<stem>`,
with `role = "surface"` and `source = "textures/arh_<stem>.dds"`. For this
example the key and source are `arh_stone` and `textures/arh_stone.dds`.
Authored colour and roughness remain in the material descriptor.

## Inputs

Forge writes albedo and normal PNGs to `generated/textures/`. Each terrain
surface also needs four matching 8-bit sidecar planes produced in the same
run, under `generated/planes/<stem>/`:

| File | Use |
| --- | --- |
| `ao.png` | Grayscale ambient occlusion → R. |
| `roughness.png` | Grayscale roughness → G. |
| `height.png` | Grayscale height → B. |
| `emissive.png` | RGB emissive input. A is opaque by default; `pack --mask-stem <stem>` uses the maximum RGB component for A. |

The authoring root is inputs-only. It supplies structural images and
calibration where the recipe requires them. Keep generated PNGs, DDS and
receipts in the scratch run. See the
[procedural recipes](../pprlib/core.py) and
[imported gemstone design](superpowers/specs/2026-11-12-gem-crystal-solids-design.md)
for material-specific modelling context.

## Generate → pack → cook → publish → validate

Use the commands in [Operations](OPERATIONS.md) for the whole flow.

1. `forge generate`: preview with `--material <id>` or omit the selector
   for all registered sources. A material ID and a source stem can differ.
2. `forge pack`: produce `arh_<stem>.png` from that run's planes. Use
   `--stem <stem>` for a selected preview; omit it for the complete pack.
3. `forge cook`: supply the complete generated and packed inventory for
   the chosen pack. Inspect the DDS files and run validation on the scratch
   candidate before installing it.
4. `forge publish`: stage only the pack-relative files you intend to
   install. The destination files must match their Git baseline.
5. `forge validate`: add `--published` to measure the installed DDS against
   the same run. The JSON report includes the inventory, roles, dimensions,
   hashes, revisions, alpha coverage and per-mip errors. Success is exit 0
   with `"violations": []`. On failure, check the `FAIL <gate>` lines on stderr
   and the affected asset records in the report.

If installation was interrupted, use `forge recover` with `--rollback` to
restore the exact recorded baseline, or `--resume` to finish installing it.
Once installation completes, restore only the affected paths through Git if
you need to undo it; see [recovery](OPERATIONS.md#recovery).
