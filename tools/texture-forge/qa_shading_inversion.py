"""QA sheets for the shading-inversion height/normal change.

Re-derives the exact post-signature pre-flatten source `I` by running the real
exporter into a throwaway pack (so `I` is what the shipped `rho` was flattened
from), then writes:

  * output_stylized/qa_shading_inversion.png
      source I | v6 relit | v12 solved relit | v12 height
  * output_stylized/qa_normal_depth.png
      albedo | v12 height | v6 normal lit | v12 normal lit

Run: `.venv/bin/python qa_shading_inversion.py`
"""
from __future__ import annotations

import argparse
import os
from pathlib import Path

import cv2
import numpy as np
from PIL import Image, ImageDraw

from forge.catalogue import _read_toml
from forge.channels.albedo import flatten_tile
from forge.diffusion import GenerationContext, GenerationMode
from forge.diffusion.channels import (
    height_from_albedo, normal_from_height, normal_strength, strength_for,
)
from forge.generation import prepare_terrain
from forge.paths import resolve

HERE = os.path.dirname(os.path.abspath(__file__))
OUT = os.path.join(HERE, "output_stylized")
VIEW = ['uranium_ore', 'emerald', 'salt', 'basalt', 'copper_ore', 'crystal']
DEPTH = ['basalt', 'salt', 'uranium_ore', 'emerald', 'ice', 'crystal']
MATS = sorted(set(VIEW) | set(DEPTH))
LIGHT = np.array([-0.436, 0.659, 0.611], np.float32)
LIGHT /= np.linalg.norm(LIGHT)
W = 240
PAD = 22


def lum(a: np.ndarray) -> np.ndarray:
    return np.asarray(0.2126 * a[..., 0] + 0.7152 * a[..., 1]
                      + 0.0722 * a[..., 2], np.float32)


def lit(N: np.ndarray, alb: np.ndarray) -> np.ndarray:
    ndl = np.clip((N * LIGHT).sum(-1), 0, 1)
    amb = 0.30 + 0.20 * np.clip(N[..., 1] * 0.5 + 0.5, 0, 1)
    return (np.clip(alb * (amb + 0.85 * ndl)[..., None], 0, 1) * 255
            ).astype(np.uint8)


def decode(path: str) -> np.ndarray:
    a = np.asarray(Image.open(path).convert('RGB')).astype(np.float32) / 255
    n = a * 2 - 1
    n /= np.linalg.norm(n, axis=-1, keepdims=True) + 1e-6
    return n


def turbo(gray: np.ndarray) -> np.ndarray:
    u8 = (np.clip(gray, 0, 1) * 255).astype(np.uint8)
    return cv2.cvtColor(cv2.applyColorMap(u8, cv2.COLORMAP_TURBO),
                        cv2.COLOR_BGR2RGB)


def up(img: np.ndarray) -> np.ndarray:
    if img.dtype != np.uint8:
        img = (np.clip(img, 0, 1) * 255).astype(np.uint8)
    return cv2.resize(img, (W, W), interpolation=cv2.INTER_NEAREST)


def derive_source(pack: Path) -> dict:
    """Compare analytic and solved normals from the same Forge preview tile."""
    data = {}
    anchor = 0.235
    for name in MATS:
        appearance = _read_toml(pack / "materials" / f"asset-material_{name}.toml")["appearance"]
        terrain = prepare_terrain(
            GenerationContext(name), GenerationMode.procedural, target_hex="#" + appearance["color_rgba"][:6],
            roughness=appearance.get("roughness", 1.0), normal_depth=anchor,
        )
        size = terrain.size
        detail, flat = flatten_tile(terrain.albedo, size)
        h_full = height_from_albedo(terrain.albedo)
        h_v6 = cv2.resize(h_full, (size, size), interpolation=cv2.INTER_AREA)
        n_v6 = normal_from_height(h_v6, strength_for(h_v6, anchor))
        strength = normal_strength(size) if terrain.normal_depth is None else strength_for(terrain.height, anchor)
        n_solved = normal_from_height(terrain.height, strength)
        data[name] = dict(I=detail, rho=flat, alb=flat, n_v6=n_v6,
                          n_v10=n_solved, h=terrain.height, anchor=anchor)
    return data


def label_row(imgs: list[np.ndarray], labels: list[str], name: str
              ) -> np.ndarray:
    strip = np.concatenate([up(i) for i in imgs], 1)
    out = np.full((strip.shape[0] + PAD, strip.shape[1], 3), 24, np.uint8)
    out[PAD:] = strip
    im = Image.fromarray(out)
    d = ImageDraw.Draw(im)
    for c, text in enumerate(labels):
        d.text((c * W + 4, 4), text, fill=(230, 230, 230))
    d.text((4, out.shape[0] - 7), name, fill=(255, 210, 90))
    return np.asarray(im)


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pack", type=Path, default=resolve().pack_root)
    args = parser.parse_args()
    os.makedirs(OUT, exist_ok=True)
    data = derive_source(args.pack)

    rows = []
    for name in VIEW:
        d = data[name]
        rows.append(label_row(
            [d['I'], lit(d['n_v6'], d['rho']), lit(d['n_v10'], d['rho']),
             turbo(d['h'])],
            ["source I (target)", "v6 relit", "v12 solved relit",
             "v12 height"], name))
    Image.fromarray(np.concatenate(rows, 0)).save(
        os.path.join(OUT, "qa_shading_inversion.png"))

    rows = []
    for name in DEPTH:
        d = data[name]
        rows.append(label_row(
            [d['alb'], turbo(d['h']), lit(d['n_v6'], d['alb']),
             lit(d['n_v10'], d['alb'])],
            ["albedo", "v12 height", "v6 normal lit",
             "v12 normal lit"], name))
    Image.fromarray(np.concatenate(rows, 0)).save(
        os.path.join(OUT, "qa_normal_depth.png"))
    print("wrote qa_shading_inversion.png and qa_normal_depth.png")


if __name__ == "__main__":
    main()
