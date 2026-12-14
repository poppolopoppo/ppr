#!/usr/bin/env python3
"""Pack generated maps through Forge and install the swap-contract DDS set."""

from __future__ import annotations

import argparse
import hashlib
import json
import os
import re
import shutil
import sys
from pathlib import Path

import cv2
import numpy as np

ROOT = Path(__file__).resolve().parents[2]
PACK = ROOT / "assets" / "worldgen" / "default"
TEXTURES = PACK / "textures"
MATERIALS = PACK / "materials"
BACKUP = ROOT / "kb" / "backup-textures"
ENCODER = ROOT / "out/build/clang-rel/tools/texture-forge/encode/texture_forge_encode"
sys.path.insert(0, str(ROOT / "tools" / "texture-forge"))
os.environ["TEXTURE_FORGE_ENCODER"] = str(ENCODER)

from forge.cook.dds import DXGI, header  # noqa: E402
from forge.cook.encode import encode  # noqa: E402

SIZE = 256


def load_rgb(path: Path) -> np.ndarray:
    image = cv2.imread(str(path), cv2.IMREAD_UNCHANGED)
    if image is None:
        raise FileNotFoundError(path)
    if image.ndim == 2:
        image = np.stack([image] * 3, axis=-1)
    image = cv2.cvtColor(image, cv2.COLOR_BGR2RGB)
    if image.dtype != np.uint8:
        image = np.clip(image * 255.0, 0, 255).astype(np.uint8) if image.dtype.kind == "f" else image.astype(np.uint8)
    return image


def load_gray(path: Path) -> np.ndarray:
    image = cv2.imread(str(path), cv2.IMREAD_UNCHANGED)
    if image is None:
        raise FileNotFoundError(path)
    if image.ndim == 3:
        image = image[..., 0]
    if image.dtype != np.uint8:
        image = np.clip(image * 255.0, 0, 255).astype(np.uint8) if image.dtype.kind == "f" else image.astype(np.uint8)
    return image


def write_dds(path: Path, rgba: np.ndarray, role: str) -> dict:
    if rgba.dtype != np.uint8 or rgba.shape != (SIZE, SIZE, 4):
        raise ValueError(f"{path}: expected uint8 {SIZE}x{SIZE}x4, got {rgba.dtype} {rgba.shape}")
    payload = encode(rgba, role=role)
    data = header(DXGI[role], SIZE, SIZE) + payload
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary = path.with_suffix(path.suffix + ".tmp")
    temporary.write_bytes(data)
    temporary.replace(path)
    return {"path": str(path.relative_to(PACK)), "bytes": len(data), "sha256": hashlib.sha256(data).hexdigest()}


def backup(path: Path) -> None:
    if not path.is_file():
        return
    target = BACKUP / path.name
    if not target.is_file():
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(path, target)


def update_color(stem: str) -> str:
    path = MATERIALS / f"asset-material_{stem}.toml"
    text = path.read_text(encoding="utf-8")
    match = re.search(r'color_rgba = "([0-9A-Fa-f]{8})"', text)
    if not match:
        raise ValueError(f"{path}: no color_rgba")
    old = match.group(1)
    alpha = old[6:8]
    new = "FFFFFFFF" if stem not in {"water", "magma"} else f"FFFFFF{alpha}"
    text = text.replace(match.group(0), f'color_rgba = "{new}"')
    path.write_text(text, encoding="utf-8")
    return new


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--source", type=Path, default=ROOT / "kb" / "generated")
    parser.add_argument("--generator", default="kb/tools/stylized_materials.py")
    args = parser.parse_args()
    source_root = args.source if args.source.is_absolute() else ROOT / args.source

    manifest = {
        "schema_version": 1,
        "pack_id": "ppr_frontier",
        "placeholder": True,
        "generator": args.generator,
        "encoder": "texture-forge",
        "materials": [],
    }
    for source in sorted(source_root.iterdir()):
        if not source.is_dir():
            continue
        stem = source.name
        record = json.loads((source / "material.json").read_text(encoding="utf-8"))
        albedo = load_rgb(source / f"{stem}_albedo.png")
        normal = load_rgb(source / f"{stem}_normal.png")
        ao = load_gray(source / f"{stem}_ao.png")
        roughness = load_gray(source / f"{stem}_roughness.png")
        height = load_gray(source / f"{stem}_height.png")
        metallic = load_gray(source / f"{stem}_metallic.png")
        emissive = load_rgb(source / f"{stem}_emissive.png")
        transmittance = load_gray(source / f"{stem}_transmittance.png")
        absorption = load_gray(source / f"{stem}_absorption.png")

        if float(record.get("emissive_strength", 0.0)) > 0.0 and int(emissive.max()) > 0:
            mask = emissive.max(axis=-1)
        else:
            mask = np.full((SIZE, SIZE), 255, np.uint8)

        albedo_rgba = np.dstack([albedo, np.full((SIZE, SIZE), 255, np.uint8)])
        normal_rgba = np.dstack([normal, np.full((SIZE, SIZE), 255, np.uint8)])
        arh = np.dstack([ao, roughness, height, mask])
        mat = np.dstack([metallic, np.zeros((SIZE, SIZE), np.uint8), transmittance, absorption])

        targets = {
            f"{stem}.dds": ("colour", albedo_rgba),
            f"{stem}_normal.dds": ("normal", normal_rgba),
            f"arh_{stem}.dds": ("surface", arh),
            f"mat_{stem}.dds": ("surface", mat),
        }
        installed = {}
        for filename, (role, rgba) in targets.items():
            target = TEXTURES / filename
            backup(target)
            installed[filename] = write_dds(target, rgba, role)

        tint = update_color(stem)
        graph = None
        for candidate in (source / f"{stem}.ptex", ROOT / "kb" / "card_graphs" / f"{stem}.ptex"):
            if candidate.is_file():
                graph = str(candidate.relative_to(ROOT)) if candidate.is_relative_to(ROOT) else str(candidate)
                break
        manifest["materials"].append({
            "id": stem,
            "placeholder": True,
            "family": record.get("family"),
            "representation": record.get("representation", "terrain"),
            "color_rgba": tint,
            "source_maps": str(source.relative_to(ROOT)) if source.is_relative_to(ROOT) else str(source),
            "source_id": record.get("source_id"),
            "source_title": record.get("source_title"),
            "source_author": record.get("source_author"),
            "source_license": record.get("source_license"),
            "recipe_cards": record.get("recipe_cards", []),
            "fallback_channels": record.get("fallback_channels", []),
            "rendered_by": record.get("rendered_by"),
            "graph": graph,
            "files": installed,
        })
        print(f"{stem:14s} packed {len(installed)} DDS")

    for path in (PACK / "materials.manifest.json", ROOT / "assets" / "materials.manifest"):
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(json.dumps(manifest, indent=2) + "\n", encoding="utf-8")
    print(f"wrote manifests for {len(manifest['materials'])} materials")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
