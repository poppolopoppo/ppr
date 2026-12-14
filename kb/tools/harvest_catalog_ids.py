#!/usr/bin/env python3
"""Download extra CC0 Material Maker samples by catalog id."""

from __future__ import annotations

import argparse
import hashlib
import json
import time
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
BASE = "https://www.materialmaker.org"
UA = "ppr-kb-catalog-harvest/1.0"


def fetch(url: str) -> bytes:
    request = urllib.request.Request(url, headers={"User-Agent": UA})
    with urllib.request.urlopen(request, timeout=60) as response:
        return response.read()


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("ids", nargs="+", type=int)
    parser.add_argument("--delay", type=float, default=0.2)
    args = parser.parse_args()

    raw = ROOT / "kb" / "raw"
    ptex_dir = raw / "ptex"
    preview_dir = raw / "previews"
    ptex_dir.mkdir(parents=True, exist_ok=True)
    preview_dir.mkdir(parents=True, exist_ok=True)

    catalog_path = raw / "catalog.json"
    catalog = json.loads(catalog_path.read_text()) if catalog_path.is_file() else None
    if catalog is None:
        catalog = json.loads(fetch(f"{BASE}/api/getMaterials"))
        catalog_path.write_text(json.dumps(catalog, indent=2) + "\n")
    meta = {str(item["id"]): item for item in catalog}

    manifest_path = ROOT / "kb" / "manifest.json"
    manifest = json.loads(manifest_path.read_text())
    existing = {str(item["id"]): item for item in manifest["materials"]}
    failures = []

    for index, material_id in enumerate(args.ids, 1):
        key = str(material_id)
        item = meta.get(key)
        if item is None:
            failures.append((key, "not in catalog"))
            continue
        if str(item.get("license", "")).upper() != "CC0":
            failures.append((key, f"license {item.get('license')}"))
            continue
        try:
            ptex_path = ptex_dir / f"{key}.ptex"
            preview_path = preview_dir / f"{key}.webp"
            entry = existing.get(key, {
                "id": key,
                "title": item.get("name"),
                "author": item.get("author"),
                "license": item.get("license"),
                "tags": [tag.strip() for tag in str(item.get("tags", "")).split(",") if tag.strip()],
            })
            if not ptex_path.is_file() or ptex_path.stat().st_size == 0:
                response = json.loads(fetch(f"{BASE}/api/getMaterial?id={key}"))
                graph = response.get("json")
                if not isinstance(graph, str) or not graph.strip():
                    raise RuntimeError("empty graph")
                ptex_path.write_text(graph, encoding="utf-8")
                entry["ptex_sha256"] = hashlib.sha256(graph.encode()).hexdigest()
                entry["ptex_bytes"] = len(graph.encode())
            if not preview_path.is_file() or preview_path.stat().st_size == 0:
                preview = fetch(f"{BASE}/data/materials/material_{key}.webp")
                preview_path.write_bytes(preview)
                entry["preview_sha256"] = hashlib.sha256(preview).hexdigest()
                entry["preview_bytes"] = len(preview)
            entry.update({
                "ptex": str(ptex_path.relative_to(ROOT / "kb")),
                "preview": str(preview_path.relative_to(ROOT / "kb")),
                "status": "ok",
                "metadata_source": "catalog",
            })
            existing[key] = entry
            print(f"[{index}/{len(args.ids)}] {key} {entry.get('title')} ({entry.get('license')})")
        except Exception as error:  # keep the batch going
            failures.append((key, str(error)))
            print(f"[{index}/{len(args.ids)}] {key} FAILED {error}")
        time.sleep(args.delay)

    manifest["materials"] = sorted(existing.values(), key=lambda entry: int(entry["id"]))
    manifest_path.write_text(json.dumps(manifest, indent=2) + "\n")
    lines = ["# Material Maker credits", "",
             "| id | title | author | license |", "|---|---|---|---|"]
    for entry in manifest["materials"]:
        lines.append(f"| [{entry['id']}]({BASE}/material?id={entry['id']}) | "
                     f"{entry.get('title') or ''} | {entry.get('author') or ''} | "
                     f"{entry.get('license') or 'UNKNOWN'} |")
    (ROOT / "kb" / "credits.md").write_text("\n".join(lines) + "\n")
    print(f"catalog {len(catalog)}; added/updated {len(args.ids) - len(failures)}; failures {failures}")
    return 0 if not failures else 1


if __name__ == "__main__":
    raise SystemExit(main())
