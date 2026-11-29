"""QA measurement harness for the v14 cavity-vein ore model.

This file is the measurement harness the design doc points at.  It is a
standalone script (no pytest) that builds the five glow-metal ore tiles with
the exporter's shipped implementation and measures the properties the design
must preserve:

  * the gloss+emissive footprint lands in the host rock's CAVITY network
  * the five ores stay distinguishable at gameplay distance (rendered)
  * the worst albedo |corr| against the shipped pack stays <= 0.90
  * the tile stays seamless (seam ratio)

Usage:
    .venv/bin/python qa_ore_candidates.py            # write the QA sheets
    .venv/bin/python qa_ore_candidates.py --measure   # print the numbers
"""
import os
import argparse
from pathlib import Path

import numpy as np
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
from forge.catalogue import _read_toml
from forge.channels.albedo import flatten_tile
from forge.color import hex_mean, render
from forge.diffusion import GenerationContext, GenerationMode
from forge.diffusion.channels import _wrap_gauss_np, height_from_albedo
from forge.generation import prepare_terrain
from forge.paths import resolve
from forge.veins import ORE_VEIN
from pprlib.quality import srgb_to_lab

OUT = os.path.join(HERE, "output_stylized")

# Use Forge's procedural preview path so the harness measures the shared
# material recipe and its painted ownership.

# ---------------------------------------------------------------------------
# Tile construction (the exporter's own pipeline, minus the GPU augment)
# ---------------------------------------------------------------------------


def seam_ratio(a: np.ndarray) -> float:
    """Border delta over adjacent-pixel p99.5 (the pack's seam metric)."""
    adj = np.concatenate([np.abs(np.diff(a, axis=0)).ravel(),
                          np.abs(np.diff(a, axis=1)).ravel()])
    p995 = float(np.percentile(adj, 99.5))
    edge = np.concatenate([a[0, :], a[-1, :], a[:, 0], a[:, -1]])
    ref = np.concatenate([a[-1, :], a[0, :], a[:, -1], a[:, 0]])
    return float(np.abs(edge - ref).mean()) / max(p995, 1e-6)


def analyse(name: str, pack: Path):
    """Albedo, gloss/emissive footprint, seam and render for one ore."""
    appearance = _read_toml(pack / "materials" / f"asset-material_{name}.toml")["appearance"]
    tint = "#" + appearance["color_rgba"][:6]
    terrain = prepare_terrain(GenerationContext(name), GenerationMode.procedural,
                              target_hex=tint, roughness=appearance.get("roughness", 1.0), normal_depth=0.235)
    small, flat = flatten_tile(terrain.albedo, terrain.size)
    fp = terrain.mineral_mask
    h = height_from_albedo(small)
    h = (h - h.min()) / max(float(h.max() - h.min()), 1e-6)
    crev = np.clip(_wrap_gauss_np(h, 4.0) - h, 0, 1)
    vein = fp > np.percentile(fp, 88)
    sw = hex_mean(tint) / 255
    return dict(albedo=small, flat=flat, fp=fp, vein=vein, crev=crev,
                swatch="#" + "".join(f"{int(v * 255):02X}" for v in sw),
                seam=seam_ratio(small),
                render=render(flat, sw))


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pack", type=Path, default=resolve().pack_root)
    parser.add_argument("--measure", action="store_true")
    args = parser.parse_args()
    names = list(ORE_VEIN)
    print("cavity locking (gloss+emissive footprint vs the cavity network):")
    data = {}
    for n in names:
        d = analyse(n, args.pack)
        data[n] = d
        ratio = d["crev"][d["vein"]].mean() / max(d["crev"][~d["vein"]].mean(), 1e-6)
        print(f"  {n:12s} crevice ratio {ratio:.2f} "
              f"-> {'VEIN' if ratio > 1.15 else 'FACES'}   "
              f"swatch {d['swatch']}   seam {d['seam']:.3f}")

    print("\nrendered tile-mean separation (gameplay distance):")
    means = {n: srgb_to_lab(data[n]["render"].reshape(-1, 3) * 255).mean(0)
             for n in names}
    pairs = sorted((float(np.linalg.norm(means[a] - means[b])), a, b)
                    for i, a in enumerate(names) for b in names[i + 1:])
    for d, a, b in pairs:
        print(f"  {a:12s} vs {b:12s} dE {d:6.1f}")

    print("\nworst albedo |corr| against the shipped pack:")
    worst = []
    for f in sorted(os.listdir(args.pack / "textures")):
        if not f.endswith(".png") or "_" in f:
            continue
        other = np.asarray(Image.open(
            args.pack / "textures" / f).convert("RGB")).astype(np.float32) / 255
        for n in names:
            if data[n]["albedo"].shape != other.shape:
                continue
            worst.append((abs(float(np.corrcoef(data[n]["albedo"].ravel(),
                                                 other.ravel())[0, 1])), n, f[:-4]))
    worst.sort(reverse=True)
    for c, n, o in worst[:5]:
        print(f"  {c:.3f}  {n} vs {o}")

    if args.measure:
        return 0

    os.makedirs(OUT, exist_ok=True)
    rows = []
    for n in names:
        d = data[n]
        rough = 0.95 * (1 - d["fp"]) + ORE_VEIN[n]["gloss"] * d["fp"]
        emis = np.clip(d["flat"] * d["fp"][..., None] * 0.85, 0, 1)
        rows.append(np.concatenate([
            np.asarray(Image.fromarray(
                (np.clip(d["albedo"], 0, 1) * 255).astype(np.uint8)).resize(
                    (256, 256), Image.LANCZOS)),
            np.asarray(Image.fromarray(
                (np.clip(rough, 0, 1) * 255).astype(np.uint8)).resize(
                    (256, 256), Image.LANCZOS))[..., None].repeat(3, -1),
            np.asarray(Image.fromarray(
                (np.clip(emis, 0, 1) * 255).astype(np.uint8)).resize(
                    (256, 256), Image.LANCZOS)),
        ], 1))
    Image.fromarray(np.concatenate(rows, 0)).save(
        os.path.join(OUT, "qa_ore_candidates.png"))
    print("\nwrote", os.path.join(OUT, "qa_ore_candidates.png"),
          "| cols: albedo | roughness | emissive | rows:", names)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
