# Phase 1 checkpoint — harvest

## What was done

- Discovered the stylized tag listing at
  `https://www.materialmaker.org/materials?type=material&count=10&license_mask=0&tag=256`.
- Discovered the site’s own download path in `mm_link.js`:
  `GET /api/getMaterial?id=<id>` returns the `.ptex` JSON in its `json` field.
- Wrote `kb/tools/harvest_materials.py` and ran it against all listing pages.
- Parsed each detail page for title, author, publication date, Material Maker
  version, license, tags, and description.
- Saved every graph and preview, and wrote `kb/manifest.json`,
  `kb/credits.md`, and the raw listing/detail pages.

## Files written

- `kb/tools/harvest_materials.py`
- `kb/manifest.json` — 210 entries.
- `kb/credits.md` — id/title/author/license table.
- `kb/raw/ptex/<id>.ptex` — 210 graphs (16.0 MB).
- `kb/raw/previews/<id>.webp` — 210 previews (3.0 MB).
- `kb/raw/pages/` — listing and detail HTML snapshots.
- `kb/progress.md` updated.

## Counts

- Listed materials: **210**.
- Downloaded graphs: **210 / 210**.
- Downloaded previews: **210 / 210**.
- Download failures: **0**.
- Valid JSON graphs with `nodes`: **210 / 210**.
- Licenses declared: **144 CC0**, **6 CC-BY-SA**, **60 no license tag**.
- Material Maker versions: 0.94 through 1.8; largest group is 1.3 (62).
- Publication dates: April 2023 through September 2026.

## Problems and decisions

- 60 materials have no license tag. They are kept for **reading and technique
  analysis only**; their geometry/parameters must not be copied into shipped
  generated assets. Cards may cite them as `seen_in`, but generation uses CC0
  sources or original compositions.
- The harvest is a snapshot. Hashes in `kb/manifest.json` make it reproducible.
- The API returns the graph as a JSON string; `.ptex` files are stored verbatim
  as that string, which is valid JSON.

## Next step

Phase 2: open five diverse graphs, document the observed JSON schema, node
types, connections, parameters, subgraphs, shader nodes, and output-to-channel
mapping in `kb/ptex-format.md`.
