#!/usr/bin/env python3
"""Per-channel range, histogram, normal and roughness checks."""

from __future__ import annotations

import argparse
import json
from pathlib import Path

from common import load_rgb, load_scalar, normal_metrics, rgb_stats, scalar_stats, seam_metrics


def find(maps: Path, stem: str, names: list[str]) -> Path | None:
    for name in names:
        for candidate in maps.glob(f"*{stem}*{name}*"):
            if candidate.suffix.lower() in {".png", ".exr", ".tif", ".tiff"}:
                return candidate
    return None


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--stem", required=True)
    parser.add_argument("--maps-dir", required=True, type=Path)
    parser.add_argument("--json", type=Path)
    parser.add_argument("--allow-flat", action="store_true", help="allow flat AO/height for glass-like materials")
    parser.add_argument("--emissive-required", action="store_true",
                        help="fail on a black emission map (declared emitter)")
    args = parser.parse_args()

    maps = args.maps_dir.resolve()
    paths = {
        "albedo": find(maps, args.stem, ["albedo", "color", "colour"]),
        "normal": find(maps, args.stem, ["normal"]),
        "roughness": find(maps, args.stem, ["rough"]),
        "height": find(maps, args.stem, ["displace", "height"]),
        "ao": find(maps, args.stem, ["occlusion", "ao"]),
        "metallic": find(maps, args.stem, ["metal"]),
        "emissive": find(maps, args.stem, ["emissive", "emission"]),
    }

    report: dict = {"stem": args.stem, "maps_dir": str(maps), "channels": {}, "violations": []}
    for channel, path in paths.items():
        if path is None:
            report["channels"][channel] = {"status": "missing"}
            report["violations"].append(f"{channel} map is missing")
            continue
        if channel == "albedo":
            image = load_rgb(path)
            if image is None:
                report["channels"][channel] = {"status": "unreadable", "path": str(path)}
                continue
            stats = rgb_stats(image)
            stats["seam"] = seam_metrics(image)
            report["channels"][channel] = {"status": "ok", "path": str(path), **stats}
            if stats["std"] < 0.015 and not args.allow_flat:
                report["violations"].append(f"albedo is nearly constant (std {stats['std']})")
            if (stats["black"] > 0.98 or stats["white"] > 0.98) and not args.allow_flat:
                report["violations"].append("albedo is almost entirely black or white")
        elif channel == "normal":
            image = load_rgb(path)
            if image is None:
                report["channels"][channel] = {"status": "unreadable", "path": str(path)}
                continue
            metrics = normal_metrics(image)
            metrics["seam"] = seam_metrics(image)
            report["channels"][channel] = {"status": "ok", "path": str(path), **metrics}
            if metrics["unit_fraction"] < 0.98:
                report["violations"].append(f"normal unit-length fraction is {metrics['unit_fraction']:.3f}")
        elif channel == "emissive":
            image = load_rgb(path)
            if image is None:
                report["channels"][channel] = {"status": "unreadable", "path": str(path)}
                continue
            maximum = image.max(axis=-1)
            coverage = float((maximum > 0.02).mean())
            report["channels"][channel] = {
                "status": "ok", "path": str(path), "coverage": round(coverage, 6),
                "max": round(float(maximum.max()), 6), "mean": round(float(maximum.mean()), 6),
            }
            if coverage == 0.0 and args.emissive_required:
                report["violations"].append("emission mask is entirely black")
        else:
            image = load_scalar(path)
            if image is None:
                report["channels"][channel] = {"status": "unreadable", "path": str(path)}
                continue
            stats = scalar_stats(image)
            stats["seam"] = seam_metrics(image)
            report["channels"][channel] = {"status": "ok", "path": str(path), **stats}
            if channel == "roughness":
                if stats["std"] < 0.015 and not args.allow_flat:
                    report["violations"].append(f"roughness is nearly constant (std {stats['std']})")
                if max(stats["clip_low"], stats["clip_high"]) > 0.05 and not args.allow_flat:
                    report["violations"].append("roughness clips at 0 or 1 on more than 5% of texels")
            if channel == "ao" and not args.allow_flat:
                if stats["mean"] < 0.2:
                    report["violations"].append(f"AO is too dark (mean {stats['mean']})")
                if stats["mean"] > 0.995 and stats["std"] < 0.005:
                    report["violations"].append("AO is completely flat white")
            if channel == "height" and stats["std"] < 0.005 and not args.allow_flat:
                report["violations"].append(f"height is nearly flat (std {stats['std']})")

    report["pass"] = not report["violations"]
    for channel, data in report["channels"].items():
        print(f"{channel:10s} {data.get('status'):10s} {data.get('path', '')}")
    for violation in report["violations"]:
        print(f"VIOLATION: {violation}")
    if args.json:
        args.json.parent.mkdir(parents=True, exist_ok=True)
        args.json.write_text(json.dumps(report, indent=2) + "\n")
    print(f"channels: {'PASS' if report['pass'] else 'FAIL'}")
    return 0 if report["pass"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
