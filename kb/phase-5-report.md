# Phase 5 checkpoint — executable cards

> **Post-phase update (2026-12-07):** the Material Maker CLI was later made to
> work on Linux via `tools/material-maker/` (patched 1.8 source + exact Godot
> 4.7.2 + Xvfb/lavapipe). The 25 maps were subsequently migrated from CC0
> community graphs; see `kb/final-report.md` and `kb/community-map.json`.


## What was done

- Wrote `kb/tools/make_card_graphs.py` and generated one minimal `.ptex` graph
  per card in `kb/card_graphs/`.
- Every node type in those graphs was checked against the 399 Material Maker
  `.mmg` definitions; missing node types: **0**.
- The native Material Maker 1.8 CLI was tested intensively:
  - minimal one-node graph,
  - absolute input/output paths,
  - numeric and string graph names,
  - empty/non-empty `export_paths`,
  - 256² and 2048²,
  - X11, Wayland, Xvfb, NVIDIA Vulkan and Lavapipe,
  - fresh config/data directories.
- The exporter still segfaulted or stalled during startup. The failure is
  recorded in `kb/problems.md`; it is not a missing node or a bad card.
- Implemented the same card operations in `kb/tools/stylized_materials.py` and
  rendered 25 material map sets. All 25 pass `skill/gates/run_gates.py` (glass
  with the intentional `--allow-flat` exception).
- Marked the 25 cards exercised by those maps as `validated: true` via
  `kb/tools/update_card_validation.py`; nine unexercised cards stay false.

## Files written

- `kb/card_graphs/*.ptex` — 34 graphs + `manifest.json`.
- `kb/tools/make_card_graphs.py`
- `kb/tools/export_retry.py` — watchdog/retry harness for the CLI.
- `kb/tools/stylized_materials.py` — deterministic fallback renderer.
- `kb/generated/*` — 25 map sets, graphs, contact sheets and gates.
- `kb/problems.md`
- `kb/progress.md` updated.

## Evidence

- `python3 kb/tools/make_card_graphs.py` → 34 graphs, all node types verified.
- `python3 kb/tools/stylized_materials.py` → 25 map sets.
- `python3 skill/gates/run_gates.py ...` → **25 / 25 pass** (glass with
  `--allow-flat`).
- Card count: **34**, validated: **25**.

## Problems and decisions

- Material Maker rendering is replaced by the documented fallback renderer for
  this host. The subgraphs remain the canonical recipes; the generated maps are
  not claimed to be Material Maker renders.
- The fallback renderer writes 256²/4 m maps, matching the engine contract.

## Next step

Phase 6: generation skill and quality gates.