#!/usr/bin/env python3
"""Download Material Maker's own node definition files for KB verification."""

from __future__ import annotations

import json
import sys
import time
import urllib.request
from pathlib import Path

BASE = "https://raw.githubusercontent.com/RodZill4/material-maker/master/"
TREE_URL = "https://api.github.com/repos/RodZill4/material-maker/git/trees/master?recursive=1"


def fetch(url: str) -> bytes:
    request = urllib.request.Request(url, headers={"User-Agent": "ppr-kb-node-defs/1.0"})
    with urllib.request.urlopen(request, timeout=60) as response:
        return response.read()


def main() -> int:
    root = Path(__file__).resolve().parents[1] / "raw" / "node_defs"
    root.mkdir(parents=True, exist_ok=True)
    tree = json.loads(fetch(TREE_URL))
    paths = [entry["path"] for entry in tree.get("tree", []) if entry["path"].endswith(".mmg")]
    print(f"node definitions: {len(paths)}")
    failures = []
    for index, path in enumerate(paths, 1):
        target = root / Path(path).name
        if target.is_file() and target.stat().st_size:
            continue
        try:
            target.write_bytes(fetch(BASE + path))
            print(f"[{index}/{len(paths)}] {path}")
        except Exception as error:
            failures.append((path, str(error)))
            print(f"[{index}/{len(paths)}] FAILED {path}: {error}", file=sys.stderr)
        time.sleep(0.05)
    (root / "_index.json").write_text(json.dumps({"paths": paths, "failures": failures}, indent=2) + "\n")
    print(f"downloaded {len(paths) - len(failures)}/{len(paths)}; failures {len(failures)}")
    return 0 if not failures else 1


if __name__ == "__main__":
    raise SystemExit(main())
