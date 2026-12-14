# Natural-material retakes Implementation Plan

> **For agentic workers:** REQUIRED SUB-SKILL: Use superpowers:subagent-driven-development (recommended) or superpowers:executing-plans to implement this plan task-by-task. Steps use checkbox (`- [ ]`) syntax for tracking.

**Goal:** Replace the 20 flagged material sets with natural-state textures: verified CC0 donors where they work, authored mineral habits where the CC0 library has no credible sample.

**Architecture:** Keep the existing 66-material swap contract. Add a `procedural` source mode to the community importer so authored maps in `kb/generated/<id>` can be installed exactly like community maps. Apply the verified donor swaps first (pebbles, magma, gneiss, breccia, tuff, rust), then add authored families to `kb/tools/stylized_materials.py` in mineral-habit groups. Each group is imported, gated, packed and visually reviewed before the next.

**Tech Stack:** Python 3.10+, NumPy/OpenCV, Pillow, existing `stylized_materials.py` primitives, Forge DDS encoder, Material Maker gate scripts.

**Spec:** `kb/retake-review.md` (concept and evidence) and `kb/retake-list.md` (scope and hard natural-state constraint).

## Global Constraints

- All 20 targets are natural materials. No bricks, tiles, mortar, plaster, concrete, planks, panels, pipes, machinery, coins, signage, text, architecture, food or decorative props.
- Shipped sources must be **CC0** or PPR-authored. Reject CC-BY-SA, CC-BY and unlicensed samples.
- Preserve the swap-contract names and layout: `<id>.dds`, `<id>_normal.dds`, `arh_<id>.dds`, `mat_<id>.dds`; 256², 9 mips.
- Every changed set must pass `run_gates.py`; gas/cloud exceptions remain `glass`, `carbon_dioxide`, `chlorine`, `hydrogen`, `natural_gas`, `oxygen`, `polluted_oxygen`, `steam`.
- Do not reuse a primary CC0 source between two materials. Authored maps are PPR-owned and may be visually related but must use distinct parameters/seeds.
- Author height first; derive normal and cavity AO from height; keep baked illumination out of albedo.

## Review Focus

- **Man-made shape language survives recolouring.** A donor must be accepted from its grayscale height and moving-light read, not from a tinted albedo alone. Test: inspect the grayscale height and three-light contact sheet for every swap.
- **A natural but wrong habit is still wrong.** Scree is not breccia; a rusty cube is not a crust; a polished sphere is not native copper. Test: per-family contact sheets before pack.
- **Authored maps can look synthetic.** Enforce scale diversity (macro 20–60 px, micro 2–5 px), irregular scatter, and no repeated grid. Test: 64/32 px review and tiling gates.
- **Procedural sources must not break provenance.** The manifest must record authored maps distinctly and retain a source graph. Test: importer record and manifest assertions.
- **Partial passes can regress the installed pack.** Never pack after a partial family without a full 66 import/gate pass. Test: full gate summary before every pack.

---

### Task 1: Procedural source mode

**Files:**
- Modify: `kb/tools/import_community_maps.py`
- Modify: `kb/tools/export_community_set.py`
- Test: temporary mapping in `/tmp/opencode/map_procedural_test.json`

**Interfaces:**
- Consumes: existing `main()`, `load_png`, `load_scalar`, `save_srgb`, `save_linear`.
- Produces: mapping entry `{"procedural": true, "source_id": "authored", "seed": <int>}`; importer reads `kb/generated/<id>/<id>_{albedo,normal,roughness,height,ao,metallic,emissive,transmittance,absorption}.png`; record fields `rendered_by: "ppr-authored"`, `source_title: "PPR authored"`, `source_license: "Original"`.

- [ ] **Step 1: Write a failing procedural-import test** that maps `gneiss` with `procedural: true` and asserts nine maps plus `material.json` with `rendered_by == "ppr-authored"`.
- [ ] **Step 2: Run the importer on the temp mapping; confirm it fails with a missing-source error.**
- [ ] **Step 3: Implement the procedural branch before the candidate lookup.** Load the nine maps from `kb/generated/<id>`, copy the fallback `.ptex` if present, and skip blend/export logic.
- [ ] **Step 4: Make `export_community_set.py` skip `procedural` entries in `source_seeds` and blend registration.**
- [ ] **Step 5: Re-run the temp import and `run_gates.py --stem gneiss`; expect PASS.**
- [ ] **Step 6: Commit the importer and export-script changes.**

---

### Task 2: Verified donor swaps

**Files:**
- Modify: `kb/community-map.json`
- Output: `kb/community-generated/<id>/` for `pebbles`, `magma`, `gneiss`, `breccia`, `tuff`, `rust`

**Interfaces:**
- Consumes: exported candidate maps in `/tmp/opencode/mm_candidates/{478,444,477,1538}`; fallback maps in `kb/generated/{gneiss,rust}`.
- Produces: map entries with distinct seeds; `pebbles=478`, `magma=444` (no blend), `breccia=477`, `tuff=1538`, `gneiss` and `rust` procedural.

- [ ] **Step 1: Set `pebbles` to `478`** with `force_fallback: ["metallic","emissive"]`, no colour tint, seed 1043.
- [ ] **Step 2: Set `magma` to `444`**, remove the `1534` blend, keep emission, `force_fallback: ["metallic"]`, seed 1038.
- [ ] **Step 3: Set `gneiss` to procedural fallback**, remove the `1115` source, seed 1029.
- [ ] **Step 4: Set `rust` to procedural fallback**, remove the `1108` source and `769` blend, seed 1051.
- [ ] **Step 5: Set `breccia` to `477`** and `tuff` to `1538`; no colour tint, `force_fallback: ["metallic","emissive"]`, seeds 1009/1060.
- [ ] **Step 6: Import the full 66 map, gate all 66, and inspect `pebbles`, `magma`, `gneiss`, `rust`, `breccia`, `tuff` contact sheets.**
- [ ] **Step 7: Pack 264 DDS, regenerate QA previews, validate all three worlds and rerun acceptance.**
- [ ] **Step 8: Commit the swap map and installed assets.**

---

### Task 3: Authored evaporites — anhydrite, calcite, gypsum

**Files:**
- Modify: `kb/tools/stylized_materials.py` (new `evaporite` parameters or a `rhomb` renderer)
- Modify: `kb/community-map.json` (`procedural: true` for the three ids)
- Test: per-material gates and contact sheets

**Interfaces:**
- Consumes: `render_evaporite`, `voronoi`, `warp`, `tones_step`, `normal_from_height`.
- Produces: `kb/generated/{anhydrite,calcite,gypsum}/` map sets; procedural map entries.

- [ ] **Step 1: Add a failing gate/contact check for authored `calcite` requiring visible rhomb cleavage and no tile grout.**
- [ ] **Step 2: Implement `calcite`** with skewed 12–40 px rhombs, two/three planar levels, faces .22–.38, edges .45–.58.
- [ ] **Step 3: Implement `anhydrite`** with warped 25–70 px beds and 7–20 px angular cleavage steps, .55–.72.
- [ ] **Step 4: Implement `gypsum`** with 20–60 px fibrous bundles, 2–4 px fibres and sparse 12–35 px blades, .30–.48 blades / .62–.78 host.
- [ ] **Step 5: Import, gate and inspect all three at 64/32 px; no man-made cues allowed.**
- [ ] **Step 6: Commit.**

---

### Task 4: Authored ores and metals — aluminum, copper, iron_ore, wolframite

**Files:**
- Modify: `kb/tools/stylized_materials.py` (bauxite pisolites, native-copper veins, banded iron, bladed wolframite)
- Modify: `kb/community-map.json`

**Interfaces:**
- Consumes: `scattered_shapes`, `voronoi`, `directional_streaks`, `render_vein`, `render_native_metal`, `render_folded`.
- Produces: authored map sets for the four ids.

- [ ] **Step 1: Decide and record whether `aluminum` means bauxite (default) or native aluminum; use bauxite pisolites unless the owner overrides.**
- [ ] **Step 2: Implement bauxite** with 5–17 px pisolites in ochre/red matrix, metallic zero, .72–.90.
- [ ] **Step 3: Implement native copper** with branching 3–9 px seams and sparse 7–18 px nuggets, metal only on copper.
- [ ] **Step 4: Implement hematite BIF** with warped 8–30 px bands, granular/chert .58–.80, specular patches .32–.50, partial metallic.
- [ ] **Step 5: Implement wolframite** with 10–35 px bladed prisms and 2–3 px striations in quartz host.
- [ ] **Step 6: Import, gate, inspect and commit.**

---

### Task 5: Authored autunite and salt

**Files:**
- Modify: `kb/tools/stylized_materials.py` (tabular plates, hopper cubes)
- Modify: `kb/community-map.json`

- [ ] **Step 1: Implement autunite** with 3–7 clusters of overlapping 6–18 px square plates, chartreuse/citron rims, no ambient emission.
- [ ] **Step 2: Implement hopper salt** with 10–30 px rotated cubes, 2–4 inward steps, jittered burial, .18–.32 terraces / .52–.70 powder.
- [ ] **Step 3: Import, gate, inspect at 64/32 px and commit.**

---

### Task 6: Authored gem habits — diamond, emerald, fluorite, ruby

**Files:**
- Modify: `kb/tools/stylized_materials.py` (octahedra, hex prisms, cubes, hexagonal barrels)
- Modify: `kb/community-map.json`

- [ ] **Step 1: Implement diamond** as sparse 12–34 px octahedra in dark kimberlite, facets .10–.23, host .65–.82.
- [ ] **Step 2: Implement emerald** as hexagonal flat-ended 10–35 px prisms in mica schist, no emission.
- [ ] **Step 3: Implement fluorite** as zoned 10–32 px cubes, colour bands not deep height cuts.
- [ ] **Step 4: Implement ruby** as 10–26 px hexagonal barrels in marble, no checker/cabochon.
- [ ] **Step 5: Import, gate, inspect all four separately and commit.**

---

### Task 7: Authored oxide crust and polluted ice

**Files:**
- Modify: `kb/tools/stylized_materials.py` (oxide scales, ice inclusions)
- Modify: `kb/community-map.json`

- [ ] **Step 1: Replace procedural rust** with 10–40 px overlapping oxide scales, chipped 2–5 px rims, derived AO/normal, no plate seams.
- [ ] **Step 2: Implement polluted ice** from a 60% ice base + 40% authored sediment/inclusion modulation, compressed macro-height, bubbles in colour/absorption not raised height.
- [ ] **Step 3: Import, gate, inspect and commit.**

---

### Task 8: Final pack and evidence

- [ ] **Step 1: Import all 66, gate 66/66, pack 264 DDS.**
- [ ] **Step 2: Regenerate `qa-preview.html`, `qa-preview.png`, `qa-preview-channels.png`, `mm-port-contact.png`, `mm-rework-contact.png`.**
- [ ] **Step 3: Validate frontier/hollows/lighting_showcase; rerun acceptance and captures.**
- [ ] **Step 4: Update `kb/final-report.md`, `kb/progress.md`, `kb/problems.md`, `kb/retake-list.md` and credits.**
- [ ] **Step 5: Commit the complete retake.**
