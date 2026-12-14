# QA preview — full community port

Generated from the **installed DDS**, not the authoring PNGs.

| File | Contents |
|---|---|
| `qa-preview.html` | Interactive DDS-decoded preview: 67 materials, all channels, lit WebGL view, A/B albedo vs lit. |
| `qa-preview.png` | 5-column overview (14 rows). Each card: albedo, normal, height / AO, roughness, metallic / emissive mask, transmittance, ARH false-colour. |
| `qa-preview-channels.png` | 67-row × 8-channel matrix at 88 px per tile. |
| `mm-port-contact.png` | 6-column lit contact sheet of all 67 installed sets. |
| `mm-retake-contact.png` | 5-column lit sheet of the 20 natural-material retakes. |
| `mm-retake5-contact.png` | Round-2 sheet: five retakes, redder ruby, `magma_rock` and a salt control. |
| `mm-retake3-contact.png` | Round-3 sheet: `crystal`, `emerald` and `pebbles`. |
| `mm-replace4-contact.png` | Round-4 sheet: `crystal`, `sand`, `anhydrite`, `regolith`, `chalk`, `dolomite`, `conglomerate`. |
| `mm-rework-contact.png` | Close-up of the earlier chalk, slime, salt, ice, pumice, obsidian, rust and water rework. |
| `mm-port-credits.md` | PPR id → CC0 source id/title/author/license. |
| `qa-preview.json` | Machine-readable file list. |

## Legend

- **normal** — PPR BC5 octahedral decoded to RGB. Blue/violet is expected; it is
  a tangent-space vector, not a colour map.
- **emissive** — the ARH alpha mask. **White is the neutral unmasked value for a
  non-emitter**, not missing data. Uranium ore, magma and the gas/particle sets
  show spatial masks; crystal now emits nothing (`emissive_strength` 0.0).
- **transmit** — MAT blue channel (transmittance).
- **ARH** (card grid, bottom-right) — false-colour R=AO, G=roughness, B=height.
- `R mean±std` — decoded relative roughness.
- `N 100%` — fraction of decoded normals within 5% of unit length.
- `E n%` — emissive-mask coverage.

The interactive viewer has an `Invert normal Y` toggle. The static sheets do
**not** flip Y; they use the engine's direct octahedral decode. Use the toggle
only to compare conventions, not as a correction.

## Result

- Materials: **67**, all from Material Maker community graphs:
  **58 unique primaries + 9 controlled repeat uses** across eight sources
  (autunite/ruby/sulfur `1106`, basalt/gneiss `1215`, calcite/fluorite `1538`,
  diamond/salt `1119`, ice/polluted ice `514`, dirt/laterite `615`,
  obsidian/magma_rock `1103`, sand/snow `1522`). 59 used sources are CC0, three
  are CC-BY and one is CC-BY-SA; see the credits table.
- Twenty natural-material retakes use community primary + donor channel blends
  or spatial masks; see `mm-retake-contact.png`.
- Round 3 re-sourced `crystal`, `emerald` and `pebbles` as single-source
  recipes; see `mm-retake3-contact.png`.
- Round 4 replaced seven materials with the owner's named samples; see
  `mm-replace4-contact.png`.
- Eight older secondary CC0 graphs supply chalk, slime, salt, ice, pumice,
  obsidian, rust, algae, magma and water detail blends.
- Gates: **67/67 pass**; `glass` plus the seven cloud/gas sets are run with the
  documented flat exception where a smooth or uniform surface is intentional.
- Installed DDS: **268/268** canonical 256², 9-mip files.
- Normal: BC5 octahedral edge p99 **1.91°**; mean absolute error ~2e-5.
- Source mapping: `kb/community-map.json`; credits:
  `kb/community-generated/credits.md`.

The preview’s normal reconstruction uses octahedral decoding to match
`grid_tiles.slang::decodeOctNormal`; the previous tool used ordinary XY + Z
reconstruction.
