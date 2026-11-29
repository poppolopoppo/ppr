"""pprdif.schedule
==================
Two-stage concurrent executor (the headline requirement).

Stage A (GPU or provided albedos in --dry): per material, generate
4 micro-variants + 1 master full-bleed periodic albedo, batched <= 4 images
per diffusion call (VRAM-limited), seeds via stable hash -> reproducible
manifest-level. Runs in a single GPU thread (torch releases the GIL during
kernels).

Stage B (CPU pool, torch ALWAYS absent): as soon as a material's albedos
land, forward channels derivation for that material; for sediment also the
18 autotile cuts + 4 bombing quadrant composites + atlas previews; after the
last material, the 7 module renders. The whole CPU fan-out overlaps the
remaining GPU work.

The event loop interleaves the stages: every completed batch immediately
queues its CPU jobs while the GPU keeps generating.
"""
from __future__ import annotations

import asyncio
import functools
import json
import os
import time
from concurrent.futures import ProcessPoolExecutor, ThreadPoolExecutor
from pathlib import Path
from typing import Dict, List, Optional

import numpy as np
from PIL import Image

from pprlib.core import CHANNELS, MATERIAL_SPECS, to_u8
from pprlib.quality import load_spec
from pprlib.scenes import MODULES

from . import prompting, stage_b
from .sampler import stable_seed

MATERIALS = list(MATERIAL_SPECS)
ATLAS_TILE_SEED = 21          # ppr_generate.py hard-codes this mask seed

# which reference sheet a crop rect belongs to (x extents measured earlier)
CROP_SHEET = {"sediment": "PPR_env2.jpg"}

SIDE = {"carved_wall": (320, 200), "platform_edge": (320, 200),
        "ladder_shaft": (320, 200), "pipe_junction": (320, 200),
        "reservoir_tank": (320, 200), "crystal_pocket": (320, 200),
        "waterfall_basin": (320, 200)}


def save_u8(arr: np.ndarray, path: str):
    os.makedirs(os.path.dirname(path), exist_ok=True)
    Image.fromarray(to_u8(arr)).save(path)


def procedural_init(material: str, seed: int, size: int) -> np.ndarray:
    """img2img init: the procedural engine's own seamless 512 canvas.

    Deterministic, torch-free, and seamless by construction — avoids the
    sheet-crop text/banner artefacts entirely while keeping the right
    composition language for SD to repaint (circular-padded UNet keeps it
    periodic through sampling). Seed offset keeps masters distinct per
    material but stable across runs.
    """
    from pprlib.core import render_material
    idx = MATERIALS.index(material)
    vm = render_material(material, size, seed + 61 * idx + 1)
    return np.clip(vm["albedo"], 0, 1)


# --------------------------------------------------------------------------
# Stage A providers
# --------------------------------------------------------------------------
def dry_albedos(material: str, seed: int, size: int, out_dir: str,
                n: int = 5) -> np.ndarray:
    """--dry: reuse the procedural engine's windows.

    variant_k = output/variants/<m>/variant_k.png when it exists, else a
    seed-shifted procedural fallback via render_material(material, seed+k).
    The master (k=n-1) slot is the existing albedo.png full-bleed source.
    """
    here = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    proc_out = os.path.join(here, "output")
    from pprlib.core import render_material
    imgs = []
    for k in range(n - 1):
        p = os.path.join(proc_out, "variants", material,
                         f"variant_{k}.png")
        if os.path.exists(p):
            im = Image.open(p).convert("RGB")
            if im.width != size:
                im = im.resize((size, size), Image.LANCZOS)
            imgs.append(np.asarray(im).astype(np.float32) / 255.0)
        else:
            vm = render_material(material, size, seed + 31 * (k + 1))
            imgs.append(np.clip(vm["albedo"], 0, 1))
    pm = os.path.join(proc_out, "materials", material, "albedo.png")
    if os.path.exists(pm):
        im = Image.open(pm).convert("RGB")
        if im.width != size:
            im = im.resize((size, size), Image.LANCZOS)
        imgs.append(np.asarray(im).astype(np.float32) / 255.0)
    else:
        vm = render_material(material, size, seed)
        imgs.append(np.clip(vm["albedo"], 0, 1))
    return np.stack(imgs)


def gpu_albedos(sampler, init: Optional[np.ndarray], prompts: Dict[str, str],
                negative: str, material: str, seed: int, size: int,
                steps: int, guidance: float, strength: float, n: int = 5,
                batch_cap: int = 4) -> np.ndarray:
    """Stage A batch: 4 variants + master, batched on the GPU."""
    from .sampler import sample_variants
    return sample_variants(sampler, prompts, negative, material, size, seed,
                           steps, guidance, strength, init, n, batch_cap)


# --------------------------------------------------------------------------
def build_sheets_and_details(out: str, size: int, seed: int) -> Dict:
    """Procedural-identical sheet bundle from the diffusion outputs."""
    from ppr_generate import (SHORT_NAMES, card_show, id_map_display,
                              sheet_channels, strip_show, water_card)
    from pprlib.core import PALETTES, encode_gray, encode_normal
    from pprlib.autotile import CASE_NAMES
    from pprlib.sheets import build_sheet1, build_sheet2

    mats = os.path.join(out, "materials")
    tdir = os.path.join(out, "tiles")

    def load_rgb(p: str) -> np.ndarray:
        a = np.asarray(Image.open(p).convert("RGB")).astype(np.float32) / 255
        return a

    materials: Dict[str, Dict] = {}
    for name in MATERIALS:
        mdir = os.path.join(mats, name)
        alb = load_rgb(os.path.join(mdir, "albedo.png"))
        if name == "water":
            card = water_card(alb, seed)
        elif name == "cavern":
            card = alb
        else:
            card = card_show(alb, name, seed)
        c = size // 2
        materials[name] = {
            "albedo": alb,
            "card": card,
            "detail": alb[c // 2:c // 2 + c, c // 2:c // 2 + c],
            "channels": {
                "albedo": to_u8(alb),
                "normal": np.asarray(
                    Image.open(os.path.join(mdir, "normal.png")).convert("RGB")),
                "emissive": np.asarray(
                    Image.open(os.path.join(mdir, "emissive.png")).convert("RGB")),
                "height": np.asarray(
                    Image.open(os.path.join(mdir, "height.png")).convert("RGB")),
                "ao": np.asarray(
                    Image.open(os.path.join(mdir, "ao.png")).convert("RGB")),
                "roughness": np.asarray(
                    Image.open(os.path.join(mdir, "roughness.png")).convert("RGB")),
                "material_id": np.asarray(
                    Image.open(os.path.join(mdir, "material_id.png")).convert("RGB")),
                "wetness": np.asarray(
                    Image.open(os.path.join(mdir, "wetness.png")).convert("RGB")),
                "fog": np.asarray(
                    Image.open(os.path.join(mdir, "fog.png")).convert("RGB")),
                "transmittance": np.asarray(
                    Image.open(os.path.join(mdir, "transmittance.png")).convert("RGB")),
            },
        }
        # sheet_channels (ppr_generate) reads top-level float masks for the
        # wetness / transmittance cards, like the procedural renderer returned
        wet = np.asarray(
            Image.open(os.path.join(mdir, "wetness.png")).convert("L")
        ).astype(np.float32) / 255.0
        tr = np.asarray(
            Image.open(os.path.join(mdir, "transmittance.png")).convert("L")
        ).astype(np.float32) / 255.0
        materials[name]["wetness"] = wet
        materials[name]["transmittance"] = tr
        materials[name]["emissive"] = np.asarray(
            Image.open(os.path.join(mdir, "emissive.png")).convert("RGB")
        ).astype(np.float32) / 255.0

    # channels row uses the display variants (same recipe as ppr_generate)
    channels = dict(sheet_channels(materials, size // 2 if size >= 256 else size))
    channels["ao"] = np.asarray(
        Image.open(os.path.join(mats, "sediment", "ao.png")).convert("RGB"))
    channels["wetness"] = materials["sediment"]["channels"]["wetness"]

    atlas_tiles: Dict[str, Dict] = {}
    for k in [f"case_{b:02d}" for b in range(16)] + ["bridge", "blob"]:
        rgba = np.asarray(
            Image.open(os.path.join(tdir, f"{k}.png")).convert("RGBA")
        ).astype(np.float32) / 255.0
        atlas_tiles[k] = {"rgba": rgba}
    atlas = {"tiles": atlas_tiles, "size": size, "material": "sediment"}
    names = {f"case_{b:02d}": CASE_NAMES[b] for b in range(16)}
    names["bridge"] = "Thin bridge (narrow passage)"
    names["blob"] = "Isolated blob (pillar / small island)"
    short = {f"case_{b:02d}": SHORT_NAMES[b] for b in range(16)}
    short["bridge"] = "Bridge"
    short["blob"] = "Blob"

    bdir = os.path.join(out, "bombing")
    variants = [load_rgb(os.path.join(bdir, f"variant_{i}.png")) for i in range(4)]
    naive = load_rgb(os.path.join(bdir, "naive_tiling.png"))
    target = load_rgb(os.path.join(bdir, "texture_bombing.png"))
    vs = [np.asarray(v * 255, np.uint8) for v in variants]
    variant_montage = np.vstack([np.hstack(vs[:2]), np.hstack(vs[2:])])
    base = vs[0]
    rot_montage = np.vstack([np.hstack([np.rot90(base, 0), base[:, ::-1]]),
                             np.hstack([np.rot90(base, 2), base[::-1]])])
    tint_montage = np.vstack([
        np.hstack([vs[0], np.clip(vs[1].astype(np.float32) *
                                  np.array([1.05, 1.0, .9]), 0, 255)]),
        np.hstack([np.clip(vs[2].astype(np.float32) *
                           np.array([.95, 1.0, 1.08]), 0, 255), vs[3]])]
    ).astype(np.uint8)
    cluster = vs[1].copy()
    cluster[40:140, 60:180] = vs[2][40:140, 60:180]

    mods_dir = os.path.join(out, "modules")
    mods = {k: load_rgb(os.path.join(mods_dir, f"{k}.png")) for k in MODULES}
    banner1 = np.hstack([mods["carved_wall"], mods["crystal_pocket"]])

    sediment_master = materials["sediment"]["albedo"]
    strip = strip_show(sediment_master, 544, 118, seed)
    hi = np.tile(sediment_master, (2, 2, 1))          # pseudo-1024 closeups
    closeups = []
    for cx, cy, rh in [(520, 540, 360), (700, 470, 280), (430, 600, 210)]:
        rw = int(rh * 86 / 118)
        crop = hi[cy - rh // 2:cy + rh // 2, cx - rw // 2:cx + rw // 2]
        crop = np.asarray(Image.fromarray(to_u8(crop)).resize(
            (86, 118), Image.LANCZOS)).astype(np.float32) / 255.0
        closeups.append(crop)

    palette_chips = [
        ["#F2D98B", "#D7B271", "#C4682F", "#8C8C8C", "#2F2F33"],
        ["#7FE9FF", "#22B9F2", "#0A84D6", "#14508A", "#17324F"],
        ["#3A1A63", "#8138C8", "#E77BF2", "#F49A8E"],
    ]
    sdir = os.path.join(out, "sheets")
    os.makedirs(sdir, exist_ok=True)
    vr = os.path.join(os.path.dirname(out), "validation_report.json")
    gate_line = "run validate_ppr_assets.py"
    if os.path.exists(vr):
        try:
            rep = json.load(open(vr))
            gate_line = f"{rep.get('passed', 0)}/{rep.get('total', 0)} passing"
        except Exception:
            pass
    bundle = {
        "materials": materials,
        "channels": channels,
        "palette_rows": dict(PALETTES),
        "palette_chips": palette_chips,
        "atlas": atlas,
        "transition_names": names,
        "transition_names_short": short,
        "transition_cells": [f"case_{b:02d}" for b in range(16)],
        "bombing": {"naive": naive, "target": target, "variants": variants,
                    "tile": size, "grid": 4, "material": "sediment"},
        "variant_montage": variant_montage,
        "rot_montage": rot_montage,
        "tint_montage": tint_montage,
        "cluster_montage": cluster,
        "modules": mods,
        "banner": banner1,
        "banner1": banner1,
        "banner2": to_u8(strip),
        "sediment_strip": to_u8(strip),
        "sediment_closeups": closeups,
        "gate_line": gate_line,
    }
    s1 = build_sheet1(bundle, os.path.join(sdir, "PPR_env_generated.png"))
    s2 = build_sheet2(bundle, os.path.join(sdir, "PPR_env2_generated.png"))
    return {"sheets": [os.path.basename(s1), os.path.basename(s2)]}


# --------------------------------------------------------------------------
async def run_pipeline(opts) -> Dict:
    """Full two-stage run; opts is the argparse namespace from the CLI."""
    t0 = time.time()
    loop = asyncio.get_running_loop()
    out, size, tile, seed = opts.out, opts.size, opts.tile, opts.seed

    spec = load_spec()
    prompts = prompting.build_prompts(spec)
    negative = prompting.NEGATIVE

    cpu = ProcessPoolExecutor(max_workers=max(1, opts.cpu_workers))
    gpuxec = ThreadPoolExecutor(max_workers=1)
    os.makedirs(out, exist_ok=True)
    cache = os.path.join(out, "cache")
    os.makedirs(cache, exist_ok=True)

    sampler = None
    ctx = None
    if not opts.dry:
        from .models import load_model
        from .sampler import Sampler
        ctx = load_model(model_dir=Path(opts.model_dir))
        if ctx.cpu_mode:
            print("[warn] CPU-only machine: diffusion is much slower on CPU")
        print(f"[model] building pipelines for {ctx.key} "
              f"(steps {opts.steps}, guidance {opts.guidance})")
        sampler = await loop.run_in_executor(
            gpuxec, lambda: Sampler(ctx, seamless=True))

    stage_a_t: Dict[str, float] = {}
    master_path: Dict[str, str] = {}
    variant_paths: Dict[str, List[str]] = {}
    channel_stats = {}

    tile_fut: Optional[asyncio.Future] = None
    bomb_futs: Optional[List[asyncio.Future]] = None
    atlas_fut: Optional[asyncio.Future] = None

    def submit(fn, *args, **kw):
        """Queue a torch-free CPU job; results overlap the GPU stage.

        Must be picklable: partial() of a module-level function, never a
        lambda (ProcessPoolExecutor).
        """
        return loop.run_in_executor(cpu, functools.partial(fn, *args, **kw))

    async def stage_a(m: str):
        t = time.time()
        if opts.dry:
            imgs = dry_albedos(m, seed, size, out)
        else:
            init = procedural_init(m, seed, size)
            imgs = await loop.run_in_executor(
                gpuxec, lambda: gpu_albedos(
                    sampler, init, prompts, negative, m, seed, size,
                    opts.steps, opts.guidance, opts.img2img_strength))
        k = 0
        for kk, img in enumerate(imgs):
            if kk == len(imgs) - 1:
                master_path[m] = os.path.join(cache, f"{m}_master.png")
                Image.fromarray(to_u8(img)).save(master_path[m])
            else:
                p = os.path.join(out, "variants", m, f"variant_{k}.png")
                save_u8(img, p)
                k += 1
        variant_paths[m] = [os.path.join(out, "variants", m, f"variant_{i}.png")
                            for i in range(k)]
        stage_a_t[m] = time.time() - t
        print(f"[stageA] {m:10s} {len(imgs)} imgs {stage_a_t[m]:5.2f}s")

    async def stage_b_for_material(m: str):
        fut = submit(stage_b.channels_job, m, master_path[m], size, seed,
                     os.path.join(out, "materials", m))
        channel_stats[m] = await fut
        nonlocal tile_fut, bomb_futs, atlas_fut
        if m == "sediment":
            tkeys = [f"case_{b:02d}" for b in range(16)] + ["bridge", "blob"]
            tfuts = [submit(stage_b.tile_job, kk, master_path[m], tile,
                            ATLAS_TILE_SEED, os.path.join(out, "tiles"))
                     for kk in tkeys]
            tile_fut = asyncio.gather(*tfuts)
            grid = 4
            btile = 256 if not opts.quick else 128
            bomb_futs = [
                asyncio.ensure_future(loop.run_in_executor(
                    cpu, functools.partial(
                        stage_b.bombing_quadrant_job,
                        q, grid // (grid // 4), variant_paths[m][:4],
                        btile, grid, seed, os.path.join(out, "bombing"))))
                for q in range(grid)]
        print(f"[stageB] {m:10s} channels "
              f"{round(channel_stats[m]['ao_mean'], 3):.3f} ao / "
              f"{round(channel_stats[m]['fog_std'], 3):.3f} fog")

    # ---- run ----------------------------------------------------------------
    for i, m in enumerate(MATERIALS):
        await stage_a(m)
        await stage_b_for_material(m)

    # modules + sheet data need ALL materials' masters
    albedo_paths = {m: master_path[m] for m in MATERIALS}
    mod_futs = [
        asyncio.ensure_future(loop.run_in_executor(
            cpu, functools.partial(
                stage_b.module_job, key, SIDE[key][0], SIDE[key][1],
                seed + i * 3, albedo_paths, size,
                os.path.join(out, "modules"))))
        for i, key in enumerate(MODULES)]
    await asyncio.gather(*mod_futs)

    # bombing quadrants -> assembled target
    if bomb_futs:
        quads = await asyncio.gather(*bomb_futs)
        await loop.run_in_executor(
            cpu, functools.partial(
                stage_b.bombing_assemble_job, quads, master_path["sediment"],
                variant_paths["sediment"],
                256 if not opts.quick else 128, 4, seed,
                os.path.join(out, "bombing")))
    if tile_fut is not None:
        await tile_fut
        atlas_fut = asyncio.ensure_future(loop.run_in_executor(
            cpu, functools.partial(
                stage_b.atlas_previews_job, os.path.join(out, "tiles"),
                tile, 22, 12, ATLAS_TILE_SEED)))
        await atlas_fut

    # ---- surfaces + sheets + QA --------------------------------------------
    sheets_info = await loop.run_in_executor(
        gpuxec, lambda: build_sheets_and_details(out, size, seed))

    from validate_ppr_assets import qa_contact_sheet
    await loop.run_in_executor(gpuxec, lambda: qa_contact_sheet(out, MATERIALS))

    runtime = time.time() - t0
    manifest = {
        "generated_by": "ppr_generate_diff.py",
        "seed": seed, "size": size, "tile_size": tile,
        "materials": MATERIALS, "channels": CHANNELS,
        "variants_per_material": 4,
        "transitions": [f"case_{b:02d}" for b in range(16)] + ["bridge", "blob"],
        "modules": MODULES,
        "runtime_sec": round(runtime, 2),
        "sheets": sheets_info["sheets"],
        "autotile_demo": f"{opts.out}/tiles/autotile_demo_map.png",
        "diffusion": {"mode": "dry" if opts.dry else "gpu",
                      "model": ctx.key if not opts.dry else None,
                      "steps": opts.steps, "guidance": opts.guidance,
                      "img2img_strength": opts.img2img_strength,
                      "stage_a_sec": {k: round(v, 2)
                                      for k, v in stage_a_t.items()},
                      "channel_stats": channel_stats},
    }
    with open(os.path.join(out, "manifest_diff.json"), "w") as fh:
        json.dump(manifest, fh, indent=2)
    cpu.shutdown(wait=False)
    gpuxec.shutdown(wait=False)
    print(f"done in {runtime:.1f}s")
    return manifest
