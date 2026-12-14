# Phase 6 checkpoint — skill and gates

## What was done

- Wrote `kb/index.md` with one line per card.
- Wrote `skill/SKILL.md`: brief decomposition, card retrieval, height-first
  construction, render, contact sheet, gates, Forge packing, iteration, and
  acceptance.
- Wrote executable gates:
  - `skill/gates/check_tiling.py` — border excess vs interior p95, with a
    sub-0.02 absolute tolerance.
  - `skill/gates/check_channels.py` — albedo variation, normal unit length,
    roughness variance/clipping, AO/height sanity, emissive coverage.
  - `skill/gates/contact_sheet.py` — plane and sphere under key/fill/rim lights.
  - `skill/gates/common.py` — BGR-safe image loading, wrap metrics, software
    preview.
  - `skill/gates/run_gates.py` — one-command gate report.

## Evidence

- `python3 skill/gates/run_gates.py --stem tan_sandstone ...` → PASS, with a
  readable 3-light sphere/plane sheet.
- `python3 skill/gates/run_gates.py` for all 25 materials → **25 / 25 PASS**
  (`glass` with `--allow-flat`).
- Gate reports and contact sheets are persisted under `kb/generated/<id>/`.

## Problems and decisions

- The first contact-sheet loader treated OpenCV BGR as RGB, swapping albedo
  colour and normal axes. Fixed and re-rendered.
- The seam metric initially used means and could not distinguish a legitimate
  joint crossing the border from a texture-wide seam. It now compares the border
  mean to the 95th percentile of interior discontinuities, with a small absolute
  tolerance.
- Non-emitter emissive maps are black by design; the gate only requires a
  non-black mask when the material declares emission.
- Glass is intentionally flat; `--allow-flat` is explicit, not a silent bypass.

## Next step

Phase 7: pack the 25 materials through Forge and install the swap-contract DDS.
