# PPR Tileset Forge — Diffusion Rebuild (Design)

> Historical provider documentation. For current authoring, see [Texture Forge](../README.md).

**Date:** 2026-11-03
**Status:** Approved-by-directive (goal mode; brainstorming Q&A opted out)

## Intent

Replace the procedural (NumPy/Voronoi/pebble-stamp) content synthesis of this
repo with a **concurrent diffusion-image-generation pipeline** that produces
higher-quality tileset assets from the three reference sheets
`PPR_env.png`, `PPR_env2.jpg`, `PPR_env3.jpg`, while keeping everything that
already works around the synthesis: the material/channel/tile contracts, the
texture-bombing compositing, and the G1–G11 validation gates.

## Findings that shaped the design

1. **No image model exists on oc-proxy.** Exhaustive probe of the local
   OpenAI-compatible proxy (`http://127.0.0.1:8080/v1`, 9 oc-proxy model IDs +
   6 upstream aliases in `/v1/models`):
   - `/v1/images/generations` → 404; no images/edits/audio routes.
   - Every model reports `output_modalities: ["text"]`.
   - Several models are not exposed upstream (`opencode2api does not expose…`),
     and several hit the shared **free-usage quota** when driven standalone.
   - `beam-free`/`flint-40b`/`pulse-alpha` respond as chat agents that can only
     *emulate* images with code (SVG/PIL) — not diffusion.
   ⇒ The "unlimited free" tier is chat-only. Conclusion: run diffusion **locally**;
   call out this conclusion explicitly because the original assumption
   ("an oc-proxy model able to generate images") is false.
2. **Local hardware is sufficient.** RTX 2080 (8 GB, CUDA 13-compatible
   sm_75), 32 CPU cores, 62 GB RAM, 185 GB free disk. Python 3.14 + venv pip
   works; torch 2.15.0 (cu13) installable; diffusers ecosystem installable.
   ⇒ SD 1.5-class and SDXL-class models both viable with fp16 + CPU offload +
   attention/VAE slicing; 512² generation ≈ 1–2 s/step.
3. **The existing pipeline is a strong chassis.** `reference_spec.json`
   (palettes, luminance percentiles, contrast, edge density, radial spectrum
   slopes per material/channel), `pprlib/autotile.py` mask/corner-bit contract,
   `pprlib/bombing.py` compositing, `pprlib/quality.py` metrics and
   `validate_ppr_assets.py` gates are all synthesis-agnostic.
   Note: validation is currently **7/11 passing** (README stale) — the
   diffusion rebuild targets full compliance, not parity with the broken state.
4. **`PPR_env3.jpg` was never analyzed.** Sheet 3's advanced biomes
   (muck, refined carbon, rusted ore, halite/salt, water volume) are
   un-governed. New pipeline must extend measurement to sheet 3.

## Approaches considered

| Approach | Verdict |
|---|---|
| A. Oc-proxy image model orchestrator | Dead: no image endpoint/model (probe evidence above). |
| B. Local diffusion (diffusers) + keep procedural chassis | **Chosen.** Uses the idle RTX 2080, preserves all validated contracts, promptable from reference palettes + img2img on reference crops. |
| C. Full re-architecture (new autotiler/channels on learned depth etc.) | Rejected for now: disproves nothing about quality; G5/G6/G8 gates are tightest exactly where a rewrite risk lives. |

## Architecture of the new pipeline

```
ppr_generate_diff.py            # entry: asyncio orchestrator
  └─ pprdif/
       spec.py        # load/extend reference_spec.json (+sheet-3 crops)
       models.py      # single SD-model context (fp16, offload, slicing)
       sampler.py     # seamless (circular-pad) sampling; batched on GPU
       channels.py    # cv2 derivation of normal/height/AO/roughness/…
       tiles.py       # wraps pprlib.autotile (masks/extents unchanged)
       bombsite.py    # wraps pprlib.bombing variants for diffusion albedos
       schedule.py    # 2-stage concurrent executor (GPU stage + CPU stage)
```

**Stage 1 (GPU, batched, single process):**
- For each material × 4 variants: img2img from the matching reference crop
  (`ref_crops/s1_*.png`, `s2_*.png`, new `s3_*.png`) at 512², seeded,
  low-medium strength, with palette-conditioned prompt text, then
  full-seamless sampling (circular padding) → periodic albedo.
- Batch across materials to keep GPU utilization high (batch = variants fan-out).
- 18 marching-squares tiles: reuse the **existing tile crop logic** — render one
  full-bleed periodic material per (material, tile-case seed), cut by the
  existing case masks. Diffusion happens once per material here, not per tile.

**Stage 2 (CPU, ProcessPoolExecutor, embarrassingly parallel):**
- Channel derivation per material (10 channels) — Sobel normals from derived
  height, cavity AO from blurred height (G6 contract), roughness/edge masks,
  wetness/fog/transmittance per material class (G7 ranges).
- 18 tile cuts + complement masks (exact `1−mask` contract, G8).
- Bombing compositing (rotation/mirror/tint/patch logic reused verbatim, G9).
- Module re-compositions (scenes compositing works on any albedo stack)
  and both contact sheets.

**Concurrency model:** two-level — (a) GPU stage packs prompts into scheduled
batches (limited by VRAM; per-batch seeds deterministic), (b) CPU stage is a
`ProcessPoolExecutor` over a material×task fan-out (7 materials × up to 28
jobs) plus a tile fan-out (18) and module fan-out (7). Estimated wall time:
GPU minutes (not hours), CPU seconds-to-minutes.

**Quality levers (higher quality than procedural):**
- Painted-detail prior of SD vs procedural sparkle/regularity artifacts.
  - img2img anchoring on real reference crops keeps ΔE22 palette (G2) and
    spectrum slope (G4) in range with far less gate-tuning.
- Negative prompts against grid/banding artifacts; CFG/step grid resolved via
  the existing `--iterate`-style tune loop reused against `style_score`.

## Non-goals / anti-goals
- No training/fine-tuning, no LoRA authoring (inference only).
- Not changing tile sizes, sheet layouts, manifest shape, or gate thresholds.
- Not relying on any network service at *generation* time (download weights
  once); the pipeline must run offline after setup.

## Corrections to the repo's record

- `PPR_env3.jpg` gets measured: new `analyze_reference.py --with-sheet3` adds
  `sheet3` crops/entries into `reference_spec.json` (crops: muck, refined
  carbon, rusted ore, halite, water panel, biome modules).
- `README.md` 11/11 claim is stale at HEAD (report says 7/11) — diffusion
  rebuild will re-run gates and update both files with live evidence.

## Risks
- VRAM: SDXL on 8 GB needs offload; fallback ladder SDXL → SD 1.5
  (already exercised in models.py; sampler picks by free-VRAM probe).
- G1 seamless failure: circular-padding patch is conv-exact; fallback is
  mirror-pad post-roll + G1 re-check.
- Gate G6 AO-correlation contract is preserved because channel derivation is
  deterministic cv2, not diffusion (diffusion only touches albedo + mask space).
- Subagent free-quota: observed "Free usage limit reached" for one background
  subagent; orchestrator falls back to inline execution for any failed leg.

## Execution plan (featured subagent orchestration)

1. **env-setup**: venv at `~/Projects/textures/.venv`, torch+diffusers+accelerate+safetensors+pillow+opencv(*already*) install, CUDA smoke test.
2. **weights**: download chosen models (SD 1.5 fine-tuned tile-capable + SDXL base fp16) to `~/Projects/textures/.models/`.
3. **sheet3-spec**: extend `analyze_reference.py` for `PPR_env3.jpg`, regenerate `reference_spec.json`.
4. **pipeline-impl**: implement `pprdif/` + `ppr_generate_diff.py` per this doc (contracts fixed).
5. **validate-fix**: run `validate_ppr_assets.py` against new outputs; iterate to 11/11; update README/VALIDATION.md.

Legs 1–3 are parallel; 4 waits on 1–3; 5 waits on 4.
