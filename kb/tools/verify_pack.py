#!/usr/bin/env python3
"""Verify that installed DDS encode the current normalized source maps."""

from __future__ import annotations

import json
import sys
from pathlib import Path

import cv2
import numpy as np

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "tools" / "texture-forge"))
import qa_preview  # noqa: E402

MAP = ROOT / "kb" / "community-map.json"
GENERATED = ROOT / "kb" / "community-generated"
TEXTURES = ROOT / "assets" / "worldgen" / "default" / "textures"
OUT = ROOT / "kb" / "evidence" / "pack-verification.json"
SIZE = 256


def corr(a: np.ndarray, b: np.ndarray) -> float:
    a = a.reshape(-1).astype(np.float32)
    b = b.reshape(-1).astype(np.float32)
    if a.std() < 1e-6 and b.std() < 1e-6:
        return 1.0
    if a.std() < 1e-6 or b.std() < 1e-6:
        return 0.0
    return float(np.corrcoef(a, b)[0, 1])


def source_rgb(path: Path) -> np.ndarray:
    image = cv2.imread(str(path), cv2.IMREAD_UNCHANGED)
    if image is None:
        raise FileNotFoundError(path)
    if image.ndim == 2:
        image = cv2.cvtColor(image, cv2.COLOR_GRAY2RGB)
    else:
        image = cv2.cvtColor(image, cv2.COLOR_BGR2RGB)
    return cv2.resize(image[..., :3], (SIZE, SIZE), interpolation=cv2.INTER_AREA).astype(np.float32) / 255.0


def source_scalar(path: Path) -> np.ndarray:
    image = cv2.imread(str(path), cv2.IMREAD_UNCHANGED)
    if image is None:
        raise FileNotFoundError(path)
    if image.ndim == 3:
        image = image[..., 0]
    return cv2.resize(image, (SIZE, SIZE), interpolation=cv2.INTER_AREA).astype(np.float32) / 255.0


def main() -> int:
    materials = json.loads(MAP.read_text())["materials"]
    report = []
    failures = []
    for stem in sorted(materials):
        source = GENERATED / stem
        try:
            source_albedo = source_rgb(source / f"{stem}_albedo.png")
            source_normal = source_rgb(source / f"{stem}_normal.png") * 2.0 - 1.0
            source_normal /= np.maximum(np.linalg.norm(source_normal, axis=-1, keepdims=True), 1e-6)
            source_height = source_scalar(source / f"{stem}_height.png")
            source_ao = source_scalar(source / f"{stem}_ao.png")
            source_rough = source_scalar(source / f"{stem}_roughness.png")
            source_metal = source_scalar(source / f"{stem}_metallic.png")
            source_emissive = source_rgb(source / f"{stem}_emissive.png")
            albedo = np.asarray(qa_preview._decode_dds(TEXTURES / f"{stem}.dds", "colour").convert("RGB"),
                                np.float32) / 255.0
            normal = np.asarray(qa_preview._reconstructed_normal(
                qa_preview._decode_dds(TEXTURES / f"{stem}_normal.dds", "normal")), np.float32) / 255.0
            arh = qa_preview._decode_dds(TEXTURES / f"arh_{stem}.dds", "surface")
            mat = qa_preview._decode_dds(TEXTURES / f"mat_{stem}.dds", "material")
            ao = np.asarray(arh.getchannel("R"), np.float32).reshape(SIZE, SIZE) / 255.0
            rough = np.asarray(arh.getchannel("G"), np.float32).reshape(SIZE, SIZE) / 255.0
            height = np.asarray(arh.getchannel("B"), np.float32).reshape(SIZE, SIZE) / 255.0
            metal = np.asarray(mat.getchannel("R"), np.float32).reshape(SIZE, SIZE) / 255.0
            emissive = np.asarray(arh.getchannel("A"), np.float32).reshape(SIZE, SIZE) / 255.0
        except FileNotFoundError as error:
            report.append({"stem": stem, "pass": False, "error": str(error)})
            failures.append(stem)
            continue

        dds_xyz = normal * 2.0 - 1.0
        dds_xyz /= np.maximum(np.linalg.norm(dds_xyz, axis=-1, keepdims=True), 1e-6)
        dot = np.clip(np.sum(dds_xyz * source_normal, axis=-1), -1.0, 1.0)
        normal_error = float(np.degrees(np.arccos(dot)).mean())
        row = {
            "stem": stem,
            "albedo": round(corr(albedo, source_albedo), 4),
            "ao": round(corr(ao, source_ao), 4),
            "roughness": round(corr(rough, source_rough), 4),
            "height": round(corr(height, source_height), 4),
            "metallic": round(corr(metal, source_metal), 4),
            "normal_mean_deg": round(normal_error, 3),
            "emissive_max_delta": round(float(np.max(np.abs(emissive - source_emissive.max(axis=-1)))), 4),
        }
        ao_threshold = 0.70 if float(source_ao.std()) < 0.03 else 0.90
        row["pass"] = (
            row["albedo"] > 0.95 and row["ao"] > ao_threshold and row["roughness"] > 0.90
            and row["height"] > 0.90 and row["normal_mean_deg"] < 10.0
        )
        if not row["pass"]:
            failures.append(stem)
        report.append(row)

    OUT.write_text(json.dumps(report, indent=2) + "\n")
    for row in report:
        if not row.get("pass"):
            print(f"FAIL {row}")
    print(f"pack verification: {len(report) - len(failures)}/{len(report)} pass -> {OUT}")
    return 0 if not failures else 1


if __name__ == "__main__":
    raise SystemExit(main())
