#!/usr/bin/env python3
"""Run all material gates for one stem and write a compact report."""

from __future__ import annotations

import argparse
import json
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--stem", required=True)
    parser.add_argument("--maps-dir", required=True, type=Path)
    parser.add_argument("--out-dir", type=Path)
    parser.add_argument("--allow-flat", action="store_true")
    parser.add_argument("--size", type=int, default=256)
    args = parser.parse_args()

    out = args.out_dir or args.maps_dir / "gates"
    out.mkdir(parents=True, exist_ok=True)
    channels = out / "channels.json"
    tiling = out / "tiling.json"

    material_path = args.maps_dir / "material.json"
    material = {}
    if material_path.is_file():
        material = json.loads(material_path.read_text())
    emissive_required = float(material.get("emissive_strength", 0.0)) > 0.0

    commands = [
        [sys.executable, str(HERE / "check_tiling.py"), str(args.maps_dir), "--json", str(tiling)],
        [sys.executable, str(HERE / "check_channels.py"), "--stem", args.stem,
         "--maps-dir", str(args.maps_dir), "--json", str(channels)],
    ]
    if args.allow_flat:
        commands[1].append("--allow-flat")
    if emissive_required:
        commands[1].append("--emissive-required")

    results = []
    for command in commands:
        completed = subprocess.run(command, capture_output=True, text=True)
        print(completed.stdout, end="")
        if completed.stderr:
            print(completed.stderr, end="", file=sys.stderr)
        results.append(completed.returncode)

    channel_data = json.loads(channels.read_text()) if channels.is_file() else {}
    maps = channel_data.get("channels", {})
    albedo = maps.get("albedo", {}).get("path")
    normal = maps.get("normal", {}).get("path")
    roughness = maps.get("roughness", {}).get("path")
    ao = maps.get("ao", {}).get("path")
    sheet = None
    if albedo and normal:
        sheet = out / "contact_sheet.png"
        command = [sys.executable, str(HERE / "contact_sheet.py"),
                   "--albedo", albedo, "--normal", normal, "--output", str(sheet),
                   "--size", str(args.size)]
        if roughness:
            command += ["--roughness", roughness]
        if ao:
            command += ["--ao", ao]
        completed = subprocess.run(command, capture_output=True, text=True)
        print(completed.stdout, end="")
        if completed.stderr:
            print(completed.stderr, end="", file=sys.stderr)
        results.append(completed.returncode)

    report = {
        "stem": args.stem,
        "pass": all(code == 0 for code in results),
        "tiling": json.loads(tiling.read_text()) if tiling.is_file() else None,
        "channels": channel_data,
        "contact_sheet": str(sheet) if sheet else None,
    }
    (out / "gates.json").write_text(json.dumps(report, indent=2) + "\n")
    print(f"gates: {'PASS' if report['pass'] else 'FAIL'} ({out / 'gates.json'})")
    return 0 if report["pass"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
