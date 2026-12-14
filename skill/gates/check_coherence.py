#!/usr/bin/env python3
"""Cross-channel coherence and installed-DDS/source agreement for one material."""

from __future__ import annotations

import argparse
import json
import sys
from pathlib import Path

import cv2
import numpy as np

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
sys.path.insert(0, str(HERE))
sys.path.insert(0, str(ROOT / "kb" / "tools"))
from common import load_rgb, load_scalar  # noqa: E402
from stylized_materials import ao_from_height, wrap_blur  # noqa: E402


def corr(a: np.ndarray, b: np.ndarray) -> float:
    a = a.reshape(-1).astype(np.float32)
    b = b.reshape(-1).astype(np.float32)
    if a.std() < 1e-6 or b.std() < 1e-6:
        return 0.0
    return float(np.corrcoef(a, b)[0, 1])


def gradient(image: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
    gx = cv2.Sobel(image, cv2.CV_32F, 1, 0, ksize=3)
    gy = cv2.Sobel(image, cv2.CV_32F, 0, 1, ksize=3)
    return gx, gy


def edge_magnitude(image: np.ndarray) -> np.ndarray:
    gx, gy = gradient(image)
    return np.sqrt(gx * gx + gy * gy)


def normal_height_direction(normal: np.ndarray, height: np.ndarray) -> float:
    xy = normal[..., :2] * 2.0 - 1.0
    gx, gy = gradient(height)
    magnitude = np.sqrt(gx * gx + gy * gy)
    normal_length = np.linalg.norm(xy, axis=-1)
    valid = (magnitude > 1e-5) & (normal_length > 1e-5)
    if not np.any(valid):
        return 0.0
    nx = xy[..., 0] / np.maximum(normal_length, 1e-6)
    ny = xy[..., 1] / np.maximum(normal_length, 1e-6)
    dot = np.abs(nx * gx + ny * gy) / np.maximum(magnitude, 1e-6)
    return float(dot[valid].mean())


def dds_maps(stem: str, textures: Path, size: int) -> dict[str, np.ndarray] | None:
    try:
        sys.path.insert(0, str(ROOT / "tools" / "texture-forge"))
        import qa_preview  # noqa: PLC0415
    except Exception:
        return None
    paths = {
        "albedo": textures / f"{stem}.dds",
        "normal": textures / f"{stem}_normal.dds",
        "arh": textures / f"arh_{stem}.dds",
        "mat": textures / f"mat_{stem}.dds",
    }
    if not all(path.is_file() for path in paths.values()):
        return None
    albedo = np.asarray(qa_preview._decode_dds(paths["albedo"], "colour").convert("RGB"), np.float32) / 255.0
    normal = np.asarray(qa_preview._reconstructed_normal(qa_preview._decode_dds(paths["normal"], "normal")),
                        np.float32) / 255.0
    arh = qa_preview._decode_dds(paths["arh"], "surface")
    mat = qa_preview._decode_dds(paths["mat"], "material")
    return {
        "albedo": cv2.resize(albedo, (size, size), interpolation=cv2.INTER_AREA),
        "normal": cv2.resize(normal, (size, size), interpolation=cv2.INTER_AREA),
        "ao": np.asarray(arh.getchannel("R"), np.float32).reshape(size, size) / 255.0,
        "roughness": np.asarray(arh.getchannel("G"), np.float32).reshape(size, size) / 255.0,
        "height": np.asarray(arh.getchannel("B"), np.float32).reshape(size, size) / 255.0,
        "metallic": np.asarray(mat.getchannel("R"), np.float32).reshape(size, size) / 255.0,
        "emissive": np.asarray(arh.getchannel("A"), np.float32).reshape(size, size) / 255.0,
    }


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--stem", required=True)
    parser.add_argument("--maps-dir", required=True, type=Path)
    parser.add_argument("--textures-dir", type=Path)
    parser.add_argument("--json", type=Path)
    parser.add_argument("--strict", action="store_true")
    args = parser.parse_args()

    maps = args.maps_dir.resolve()
    albedo = load_rgb(maps / f"{args.stem}_albedo.png")
    normal = load_rgb(maps / f"{args.stem}_normal.png")
    height = load_scalar(maps / f"{args.stem}_height.png")
    ao = load_scalar(maps / f"{args.stem}_ao.png")
    roughness = load_scalar(maps / f"{args.stem}_roughness.png")
    if any(image is None for image in (albedo, normal, height, ao, roughness)):
        raise SystemExit(f"{args.stem}: missing one of albedo/normal/height/ao/roughness")
    size = albedo.shape[0]
    gray = cv2.cvtColor(albedo, cv2.COLOR_RGB2GRAY)

    expected_ao = ao_from_height(height, 0.55)
    report = {
        "stem": args.stem,
        "albedo_height_edge": round(corr(edge_magnitude(gray), edge_magnitude(height)), 4),
        "normal_height_direction": round(normal_height_direction(normal, height), 4),
        "ao_height_model": round(corr(ao, expected_ao), 4),
        "roughness_height": round(abs(corr(roughness, height)), 4),
        "violations": [],
        "advisories": [],
    }
    if report["albedo_height_edge"] < 0.15:
        report["advisories"].append("albedo structure and height are weakly aligned")
    if report["normal_height_direction"] < 0.25:
        report["violations"].append("normal map does not follow the height gradient")
    if report["ao_height_model"] < 0.80:
        report["advisories"].append("AO does not match the height-derived AO model")
    if report["roughness_height"] < 0.05:
        report["advisories"].append("roughness is weakly related to height")

    if args.textures_dir:
        installed = dds_maps(args.stem, args.textures_dir, size)
        if installed is None:
            report["installed"] = {"status": "missing"}
        else:
            report["installed"] = {
                "albedo_source_corr": round(corr(installed["albedo"], albedo), 4),
                "ao_source_corr": round(corr(installed["ao"], ao), 4),
                "roughness_source_corr": round(corr(installed["roughness"], roughness), 4),
                "height_source_corr": round(corr(installed["height"], height), 4),
                "normal_source_direction": round(normal_height_direction(
                    installed["normal"], height), 4),
            }
            if report["installed"]["albedo_source_corr"] < 0.95:
                report["violations"].append("installed DDS albedo does not match the source map")
            for channel in ("ao", "roughness", "height"):
                if report["installed"][f"{channel}_source_corr"] < 0.90:
                    report["violations"].append(f"installed DDS {channel} does not match the source map")

    report["pass"] = not report["violations"]
    for key, value in report.items():
        if key not in {"violations", "advisories", "pass", "installed"}:
            print(f"{key:28s} {value}")
    if "installed" in report:
        print(f"installed {report['installed']}")
    for advisory in report["advisories"]:
        print(f"ADVISORY: {advisory}")
    for violation in report["violations"]:
        print(f"COHERENCE: {violation}")
    print(f"coherence: {'PASS' if report['pass'] else 'FAIL'}")
    if args.json:
        args.json.parent.mkdir(parents=True, exist_ok=True)
        args.json.write_text(json.dumps(report, indent=2) + "\n")
    return 0 if report["pass"] or not args.strict else 1


if __name__ == "__main__":
    raise SystemExit(main())
