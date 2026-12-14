#!/usr/bin/env python3
"""Check wrap seams on texture maps. Usage: check_tiling.py PATH..."""

from __future__ import annotations

import argparse
import json
from pathlib import Path

from common import load_rgb, seam_metrics


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("paths", nargs="+", type=Path)
    parser.add_argument("--json", type=Path)
    parser.add_argument("--threshold", type=float, default=4.0)
    args = parser.parse_args()

    files = []
    for path in args.paths:
        if path.is_dir():
            files.extend(sorted(
                p for p in path.rglob("*")
                if p.suffix.lower() in {".png", ".exr", ".tif", ".tiff"}
                and p.name != "contact_sheet.png"
                and "gates" not in p.parts
            ))
        else:
            files.append(path)

    records = []
    for path in files:
        image = load_rgb(path)
        if image is None:
            records.append({"file": str(path), "status": "unreadable"})
            continue
        metrics = seam_metrics(image)
        # A tiny absolute discontinuity is below perceptual/8-bit relevance even
        # when the interior is almost flat and the ratio is large.
        metrics["pass"] = metrics["ratio_max"] <= args.threshold or max(
            metrics["seam_h"], metrics["seam_v"]) <= 0.02
        records.append({"file": str(path), **metrics, "status": "ok"})
        print(f"{path.name:48s} ratio_max={metrics['ratio_max']:6.3f} "
              f"({'PASS' if metrics['pass'] else 'FAIL'})")

    result = {
        "threshold": args.threshold,
        "files": records,
        "failures": sum(1 for record in records if record.get("status") != "ok" or not record.get("pass", False)),
    }
    if args.json:
        args.json.parent.mkdir(parents=True, exist_ok=True)
        args.json.write_text(json.dumps(result, indent=2) + "\n")
    print(f"tiling: {len(records) - result['failures']}/{len(records)} pass")
    return 0 if result["failures"] == 0 else 1


if __name__ == "__main__":
    raise SystemExit(main())
