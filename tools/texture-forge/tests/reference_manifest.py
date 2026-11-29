"""Manifest helpers for the one-time reference archive and its fixture tests."""

import hashlib
import json
from pathlib import PurePosixPath


def _relative(value):
    path = PurePosixPath(value)
    if (not path.parts or path.is_absolute() or ".." in path.parts or "\\" in value
            or ":" in value or path.as_posix() != value):
        raise ValueError(f"invalid archive path: {value!r}")
    return path


def _rows(root, entries):
    rows = []
    originals, outputs = set(), set()
    for origin, original, output in sorted(entries, key=lambda entry: entry[2]):
        _relative(original)
        relative = _relative(output)
        if origin not in ("stash", "live") or relative.as_posix() == "manifest.json":
            raise ValueError(f"invalid archive entry: {origin} {output}")
        if (origin, original) in originals or output in outputs:
            raise ValueError(f"duplicate archive entry: {origin} {original} -> {output}")
        originals.add((origin, original))
        outputs.add(output)

        path = root / relative
        if not path.is_file() or path.resolve() != path:
            raise ValueError(f"expected a regular archive file: {path}")
        content = path.read_bytes()
        rows.append({"origin": origin, "path": original, "archive_path": output,
                     "size": len(content), "sha256": hashlib.sha256(content).hexdigest()})
    return rows


def _inventory(root):
    files = set()
    for path in root.rglob("*"):
        if path.is_symlink() or not (path.is_dir() or path.is_file()):
            raise ValueError(f"unexpected archive entry: {path}")
        if path.is_file():
            files.add(path.relative_to(root).as_posix())
    return files - {"manifest.json"}


def _check_inventory(root, rows):
    expected = {row["archive_path"] for row in rows}
    actual = _inventory(root)
    if actual != expected:
        raise ValueError(f"archive inventory mismatch: missing {sorted(expected - actual)}, extra {sorted(actual - expected)}")


def write_manifest(root, entries):
    root = root.resolve(strict=True)
    rows = _rows(root, entries)
    _check_inventory(root, rows)
    content = (json.dumps({"schema_version": 1, "files": rows}, indent=2) + "\n").encode()
    with (root / "manifest.json").open("xb") as file:
        file.write(content)
    return hashlib.sha256(content).hexdigest()


def verify_manifest(root, digest):
    root = root.resolve(strict=True)
    path = root / "manifest.json"
    if path.is_symlink():
        raise ValueError(f"expected a regular manifest: {path}")
    content = path.read_bytes()
    if hashlib.sha256(content).hexdigest() != digest:
        raise ValueError("archive manifest hash mismatch")

    manifest = json.loads(content)
    if manifest["schema_version"] != 1:
        raise ValueError("unknown archive manifest schema")
    recorded = manifest["files"]
    _check_inventory(root, recorded)
    actual = _rows(root, [(row["origin"], row["path"], row["archive_path"]) for row in recorded])
    if actual != recorded:
        raise ValueError("archive file size or hash mismatch")
    return manifest
