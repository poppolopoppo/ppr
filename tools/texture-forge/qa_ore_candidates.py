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
import sys

import numpy as np
from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)

import ppr_export_stylized as X
from forge.diffusion.channels import _seam_blend, _wrap_gauss_np, height_from_albedo
from pprlib.quality import srgb_to_lab

SHIP = "/home/bek/Projects/ppr/assets/worldgen/stylized"
OUT = os.path.join(HERE, "output_stylized")

# The ore model itself (ORE_VEIN / VEIN_PARAMS / cavity_field / ore_veins /
# retint / game_swatch / render) lives in the exporter; this harness only
# builds tiles through the exporter's code path and measures it. Keeping one
# copy of the algorithm means the numbers always measure what ships.

# ---------------------------------------------------------------------------
# Tile construction (the exporter's own pipeline, minus the GPU augment)
# ---------------------------------------------------------------------------


def build(name: str) -> np.ndarray:
    """The full pre-flatten ore tile, built exactly as the exporter does.

    Mirrors `export_material`'s vein branch (family_albedo ->
    vary_structure -> retint toward the stain -> wear_layers -> ore_veins)
    without the GPU augment, which is a cache hit or a procedural pass
    offline.
    """
    model = X.ORE_VEIN[name]
    src, _ = X.family_albedo("dark_rock", name)
    v = X.vary_structure(src, name)
    chips = [model["stain"],
             X._chip_scale(model["stain"], 0.62),
             X._chip_scale(model["stain"], 1.30),
             X._chip_scale(model["stain"], 0.42)]
    alb = X.retint(v, model["stain"], chips, seed_key=name)
    alb = X.wear_layers(alb, name)
    return X.ore_veins(alb, name, model)


def shipped_swatch(name: str) -> str:
    """The swatch the pack would ship: 45% game swatch + 55% texture mean."""
    import re
    path = os.path.join(SHIP, "materials", f"asset-material_{name}.toml")
    text = open(path).read()
    return "#" + re.search(r'color_rgba = "([0-9A-F]{8})"', text).group(1)[:6]


def seam_ratio(a: np.ndarray) -> float:
    """Border delta over adjacent-pixel p99.5 (the pack's seam metric)."""
    adj = np.concatenate([np.abs(np.diff(a, axis=0)).ravel(),
                          np.abs(np.diff(a, axis=1)).ravel()])
    p995 = float(np.percentile(adj, 99.5))
    edge = np.concatenate([a[0, :], a[-1, :], a[:, 0], a[:, -1]])
    ref = np.concatenate([a[-1, :], a[0, :], a[:, -1], a[:, 0]])
    return float(np.abs(edge - ref).mean()) / max(p995, 1e-6)


def analyse(name: str):
    """Albedo, gloss/emissive footprint, seam and render for one ore."""
    alb = build(name)
    small = np.asarray(Image.fromarray(
        (np.clip(alb, 0, 1) * 255).astype(np.uint8)).resize((256, 256),
                                                             Image.LANCZOS)).astype(np.float32) / 255
    I_src = _seam_blend(small, band=3)
    flat = X.flatten_albedo(I_src)
    fp = X._mineral_footprint(I_src, flat)
    h = height_from_albedo(small)
    h = (h - h.min()) / max(float(h.max() - h.min()), 1e-6)
    crev = np.clip(_wrap_gauss_np(h, 4.0) - h, 0, 1)
    vein = fp > np.percentile(fp, 88)
    gs = np.array([int(X.game_swatch(name)[i:i + 2], 16)
                   for i in (1, 3, 5)]) / 255.0
    sw = gs * 0.45 + flat.reshape(-1, 3).mean(0) * 0.55
    return dict(albedo=small, flat=flat, fp=fp, vein=vein, crev=crev,
                swatch="#" + "".join(f"{int(v * 255):02X}" for v in sw),
                seam=seam_ratio(small),
                render=X.render(small, sw))


def main() -> int:
    names = list(X.ORE_VEIN)
    print("cavity locking (gloss+emissive footprint vs the cavity network):")
    data = {}
    for n in names:
        d = analyse(n)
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
    for f in sorted(os.listdir(os.path.join(SHIP, "textures"))):
        if not f.endswith(".png") or "_" in f:
            continue
        other = np.asarray(Image.open(
            os.path.join(SHIP, "textures", f)).convert("RGB")).astype(np.float32) / 255
        for n in names:
            worst.append((abs(float(np.corrcoef(data[n]["albedo"].ravel(),
                                                 other.ravel())[0, 1])), n, f[:-4]))
    worst.sort(reverse=True)
    for c, n, o in worst[:5]:
        print(f"  {c:.3f}  {n} vs {o}")

    if "--measure" in sys.argv:
        return 0

    os.makedirs(OUT, exist_ok=True)
    rows = []
    for n in names:
        d = data[n]
        rough = 0.95 * (1 - d["fp"]) + 0.30 * d["fp"]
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
