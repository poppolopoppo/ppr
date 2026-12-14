#!/usr/bin/env python3
"""Seed, export and record every community graph referenced by the mapping."""

from __future__ import annotations

import argparse
import json
import subprocess
import sys
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
RUNNER = ROOT / "tools" / "material-maker" / "run_export.py"
SOURCES = ROOT / "kb" / "community-sources"
STATUS = ROOT / "kb" / "community-generated" / "export-status.json"


def seed_graph(data: dict, seed: int) -> dict:
    graph = json.loads(json.dumps(data))
    graph["seed_int"] = seed

    def walk(nodes: list[dict]) -> None:
        for index, node in enumerate(nodes):
            if "seed" in node:
                node["seed"] = seed + index * 17
            if "seed_int" in node:
                node["seed_int"] = seed + index * 31
            if "seed_value" in node:
                node["seed_value"] = (seed + index * 13) % 1000
            if node.get("type") == "graph" and isinstance(node.get("nodes"), list):
                walk(node["nodes"])

    walk(graph.get("nodes", []))
    return graph


def source_seeds(mapping: dict) -> dict[str, tuple[int, str]]:
    seeds: dict[str, tuple[int, str]] = {}
    for ppr_id, entry in mapping["materials"].items():
        if entry.get("procedural"):
            continue
        source_id = str(entry["source_id"])
        seed = entry.get("seed")
        if seed is None:
            raise SystemExit(f"{ppr_id}: missing seed")
        seed = int(seed)
        if source_id in seeds and seeds[source_id][0] != seed:
            raise SystemExit(
                f"{ppr_id}: source {source_id} is shared with {seeds[source_id][1]} "
                f"using a different seed; give shared sources distinct export directories"
            )
        seeds[source_id] = (seed, ppr_id)

    for ppr_id, entry in mapping["materials"].items():
        if entry.get("procedural"):
            continue
        blends = []
        if entry.get("blend"):
            blends.append(entry["blend"])
        blends.extend(entry.get("blends", []))
        for blend in blends:
            blend_id = str(blend["source_id"])
            blend_seed = 7000 + (-int(blend_id)) % 1000
            seeds.setdefault(blend_id, (blend_seed, f"{ppr_id}:blend"))
        for layer in entry.get("layers", []):
            layer_id = str(layer["source_id"])
            layer_seed = 8000 + (-int(layer_id)) % 1000
            seeds.setdefault(layer_id, (layer_seed, f"{ppr_id}:layer"))
            mask = layer.get("mask")
            if mask:
                mask_id = str(mask["source_id"])
                mask_seed = 9000 + (-int(mask_id)) % 1000
                seeds.setdefault(mask_id, (mask_seed, f"{ppr_id}:mask"))
        metal_mask = entry.get("metallic_from_mask")
        if metal_mask:
            metal_id = str(metal_mask["source_id"])
            metal_seed = 9500 + (-int(metal_id)) % 500
            seeds.setdefault(metal_id, (metal_seed, f"{ppr_id}:metallic"))
    return seeds


def newest_map(directory: Path, source_id: str) -> float:
    stamps = [
        path.stat().st_mtime
        for path in directory.glob(f"{source_id}*")
        if path.suffix in {".png", ".exr"}
    ]
    return max(stamps, default=0.0)


def fresh(directory: Path, graph: Path, source_id: str) -> bool:
    return newest_map(directory, source_id) >= graph.stat().st_mtime


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--mapping", type=Path, default=ROOT / "kb" / "community-map.json")
    parser.add_argument("--candidates", type=Path, default=Path("/tmp/opencode/mm_candidates"))
    parser.add_argument("--timeout", type=float, default=1200.0)
    parser.add_argument("--jobs", type=int, default=5)
    parser.add_argument("--force", action="store_true", help="re-export even when maps are newer than the graph")
    parser.add_argument("--skip-existing", action="store_true", help="keep sources that already have any exported map")
    parser.add_argument("--only", default="", help="comma-separated source ids")
    args = parser.parse_args()

    mapping = json.loads(args.mapping.read_text())
    seeds = source_seeds(mapping)
    only = {item.strip() for item in args.only.split(",") if item.strip()}
    if only:
        seeds = {sid: value for sid, value in seeds.items() if sid in only}

    SOURCES.mkdir(parents=True, exist_ok=True)
    args.candidates.mkdir(parents=True, exist_ok=True)
    jobs: list[tuple[str, int, subprocess.Popen, object]] = []
    results = []
    pending = sorted(seeds.items(), key=lambda item: int(item[0]))
    running = 0

    for source_id, (seed, owner) in pending:
        out = args.candidates / source_id
        if args.skip_existing and newest_map(out, source_id) > 0:
            results.append({"source_id": source_id, "owner": owner, "seed": seed, "status": "existing"})
            print(f"{source_id:5s} existing ({owner})")
            continue

        graph_path = SOURCES / f"{source_id}.ptex"
        graph = seed_graph(json.loads((ROOT / "kb" / "raw" / "ptex" / f"{source_id}.ptex").read_text()), seed)
        payload = json.dumps(graph, indent=1) + "\n"
        existing = json.loads(graph_path.read_text()) if graph_path.is_file() else None
        if existing != graph:
            graph_path.write_text(payload)

        out.mkdir(parents=True, exist_ok=True)
        if not args.force and fresh(out, graph_path, source_id):
            results.append({"source_id": source_id, "owner": owner, "seed": seed, "status": "fresh"})
            print(f"{source_id:5s} fresh ({owner})")
            continue

        while running >= args.jobs:
            for index, (sid, job_seed, process, log) in enumerate(jobs):
                if process.poll() is not None:
                    results.append(finish(sid, job_seed, process, log, out))
                    jobs.pop(index)
                    running -= 1
                    break
            else:
                time.sleep(0.5)

        log = (out / "wrapper.log").open("w", encoding="utf-8")
        command = [
            sys.executable, str(RUNNER),
            "--graph", str(graph_path), "--out", str(out),
            "--size", "256", "--expect", "1", "--timeout", str(args.timeout),
        ]
        process = subprocess.Popen(command, stdout=log, stderr=subprocess.STDOUT)
        jobs.append((source_id, seed, process, log))
        running += 1
        print(f"{source_id:5s} start ({owner}) seed={seed}")

    while jobs:
        for index, (sid, job_seed, process, log) in enumerate(jobs):
            if process.poll() is not None:
                results.append(finish(sid, job_seed, process, log, args.candidates / sid))
                jobs.pop(index)
                break
        else:
            time.sleep(0.5)

    STATUS.parent.mkdir(parents=True, exist_ok=True)
    STATUS.write_text(json.dumps(results, indent=2) + "\n")
    exported = sum(1 for item in results if item["status"] == "exported")
    incomplete = [item for item in results if item["status"] not in {"exported", "fresh", "existing"}]
    print(f"exported {exported}; fresh {len(results) - exported}; incomplete {len(incomplete)}")
    for item in incomplete:
        print(f"  {item['source_id']}: {item['status']} files={item['files']} rc={item['rc']}")
    return 0 if not incomplete else 1


def finish(source_id: str, seed: int, process: subprocess.Popen, log, out: Path) -> dict:
    rc = process.wait()
    log.close()
    files = len(list(out.glob("*.png"))) + len(list(out.glob("*.exr")))
    status = "exported" if files else ("incomplete" if rc == 0 else "failed")
    return {"source_id": source_id, "seed": seed, "status": status, "files": files, "rc": rc}


if __name__ == "__main__":
    raise SystemExit(main())
