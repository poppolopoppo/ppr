#!/usr/bin/env python3
"""Verify the installed Material Maker bindings or a historical four-map export.

Checks, per material set:
- mapping source exists in kb/manifest.json with matching author/license;
- the preferred source graph hash matches the manifest and the copied graph;
- installed DDS bindings, formats and hashes match the Forge receipt and lock;
- with --reference-pack, check the original four DDS per reference material
  against the archived manifest instead;
- the decoded-DDS/source verifier and QA preview agree with the mapping.

Run from the repository root:
    tools/texture-forge/.venv/bin/python kb/tools/verify_provenance.py
"""

from __future__ import annotations

import argparse
import hashlib
import json
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
PACK = ROOT / "assets" / "worldgen" / "default"
FAILURES: list[str] = []

# DXGI_FORMAT values used by the swap contract.
BC7_SRGB = 99
BC5_UNORM = 83
BC7_UNORM = 98


def fail(message: str) -> None:
    FAILURES.append(message)


def sha256(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def dds_header(path: Path) -> tuple[int, int, int, int]:
    data = path.read_bytes()
    if data[:4] != b"DDS ":
        raise ValueError(f"{path.name}: not a DDS file")
    height = struct.unpack_from("<I", data, 12)[0]
    width = struct.unpack_from("<I", data, 16)[0]
    mips = struct.unpack_from("<I", data, 28)[0]
    format_ = struct.unpack_from("<I", data, 128)[0]
    return width, height, mips, format_


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--reference-pack", type=Path, help="Historical export containing textures/*.dds")
    args = parser.parse_args()

    mapping = json.loads((ROOT / "kb" / "community-map.json").read_text())["materials"]
    manifest = {str(item["id"]): item for item in
                json.loads((ROOT / "kb" / "manifest.json").read_text())["materials"]}
    pack_manifest = json.loads((ROOT / "kb/evidence/materials.manifest.json").read_text())
    pack_materials = {item["id"]: item for item in pack_manifest["materials"]}
    records = {
        stem: json.loads((ROOT / "kb" / "community-generated" / stem / "material.json").read_text())
        for stem in mapping
    }

    # ------------------------------------------------------------------
    # mapping -> manifest -> copied graph
    # ------------------------------------------------------------------
    for stem, entry in sorted(mapping.items()):
        source_id = str(entry["source_id"])
        source = manifest.get(source_id)
        if source is None:
            fail(f"{stem}: source {source_id} is absent from kb/manifest.json")
            continue

        # The manifest hash always covers the raw API download. The installer
        # prefers a seeded export graph from kb/community-sources when present,
        # and the material's graph copy must equal whichever graph was used.
        raw = ROOT / "kb" / "raw" / "ptex" / f"{source_id}.ptex"
        preferred = ROOT / "kb" / "community-sources" / f"{source_id}.ptex"
        if not raw.is_file():
            fail(f"{stem}: no raw source graph for {source_id}")
            continue
        if source.get("ptex_sha256") and sha256(raw) != source["ptex_sha256"]:
            fail(f"{stem}: raw graph hash differs from kb/manifest.json")
        if not preferred.is_file():
            preferred = raw

        copy = ROOT / "kb" / "community-generated" / stem / f"{stem}.ptex"
        if copy.is_file() and sha256(copy) != sha256(preferred):
            fail(f"{stem}: installed graph copy differs from the export graph")
        try:
            graph = json.loads(preferred.read_text())
            if not graph.get("nodes"):
                fail(f"{stem}: source graph has no Material Maker nodes")
        except (json.JSONDecodeError, OSError):
            fail(f"{stem}: source graph is not readable JSON")

        record = records[stem]
        if str(record.get("source_id")) != source_id:
            fail(f"{stem}: record source_id {record.get('source_id')} != mapping {source_id}")
        for field, key in (("source_title", "title"), ("source_author", "author"),
                           ("source_license", "license")):
            if record.get(field) != source.get(key):
                fail(f"{stem}: record {field} disagrees with the manifest")

        if not record.get("rendered_by"):
            fail(f"{stem}: record has no rendered_by provenance")
        if not isinstance(record.get("fallback_channels"), list):
            fail(f"{stem}: record has no fallback_channels list")

    # ------------------------------------------------------------------
    # Current runtime bindings and the historical export have distinct contracts.
    # ------------------------------------------------------------------
    if args.reference_pack is None:
        sys.path.insert(0, str(ROOT / "tools/texture-forge"))
        from forge.qa.material_maker import audit_installed

        lock = ROOT / "art/materials/material-maker/sources.lock.json"
        try:
            audit = audit_installed(PACK, lock.read_bytes())
        except (ValueError, KeyError, OSError) as error:
            fail(f"installed pack: {error}")
        else:
            # Forge verifies the exact lock, which also includes Showcase donors.
            print(f"installed materials: {len(audit['materials'])}")
            for stem in sorted(mapping.keys() - audit["materials"].keys()):
                fail(f"{stem}: community material missing from installed inventory")
            for path in audit["unregistered_dds"]:
                fail(f"unregistered DDS: {path}")
        print("DDS scope: installed Forge bindings")
    else:
        print(f"DDS scope: four-map reference {args.reference_pack}")

    roles = {"colour": BC7_SRGB, "normal": BC5_UNORM, "surface": BC7_UNORM, "material": BC7_UNORM}
    for stem in sorted(mapping):
        item = pack_materials.get(stem)
        if item is None:
            fail(f"{stem}: absent from materials.manifest.json")
            continue
        source = manifest.get(str(mapping[stem]["source_id"]))
        if source and item.get("source_license") != source["license"]:
            fail(f"{stem}: pack manifest license disagrees with kb/manifest.json")
        if args.reference_pack is None:
            continue
        for filename, role in ((f"{stem}.dds", "colour"), (f"{stem}_normal.dds", "normal"),
                               (f"arh_{stem}.dds", "surface"), (f"mat_{stem}.dds", "material")):
            path = args.reference_pack / "textures" / filename
            if not path.is_file():
                fail(f"{stem}: missing {filename}")
                continue
            info = item["files"].get(filename)
            if not info or info["path"] != f"textures/{filename}" or sha256(path) != info["sha256"]:
                fail(f"{stem}: {filename} differs from materials.manifest.json")
                continue
            width, height, mips, format_ = dds_header(path)
            if (width, height, mips) != (256, 256, 9):
                fail(f"{stem}: {filename} is {width}x{height} with {mips} mips")
            if format_ != roles[role]:
                fail(f"{stem}: {filename} format {format_} != {roles[role]} for role {role}")

    generator = pack_manifest.get("generator", "")
    if "Material Maker" not in generator:
        fail(f"materials.manifest.json records an unexpected generator: {generator!r}")

    # ------------------------------------------------------------------
    # verifier and preview artifacts
    # ------------------------------------------------------------------
    verification = json.loads((ROOT / "kb" / "evidence" / "pack-verification.json").read_text())
    if len(verification) != len(mapping):
        fail(f"pack-verification.json covers {len(verification)} sets, not {len(mapping)}")
    for row in verification:
        if not row.get("pass"):
            fail(f"{row['stem']}: pack verification failed")

    preview = json.loads((ROOT / "kb" / "evidence" / "qa-preview.json").read_text())
    if preview.get("count") != len(mapping):
        fail(f"qa-preview.json count {preview.get('count')} != {len(mapping)}")

    # ------------------------------------------------------------------
    # report
    # ------------------------------------------------------------------
    licenses = {}
    for entry in mapping.values():
        license_ = manifest[str(entry["source_id"])]["license"]
        licenses[license_] = licenses.get(license_, 0) + 1
    print(f"reference materials: {len(mapping)}")
    print(f"licenses (per material): {dict(sorted(licenses.items()))}")
    print(f"reference generator: {generator}")
    print(f"archived decoded-DDS/source verification: {sum(1 for row in verification if row.get('pass'))}"
          f"/{len(verification)}")
    seeded = sum(1 for record in records.values() if record.get("seed_applied"))
    used_ids = {str(entry["source_id"]) for entry in mapping.values()}
    seeded_graphs = sum(1 for source_id in used_ids
                        if (ROOT / "kb" / "community-sources" / f"{source_id}.ptex").is_file())
    print(f"used sources with seeded export graphs: {seeded_graphs}; "
          f"{seeded} materials record seed_applied")
    print(f"qa preview: {preview.get('count')} materials")
    if FAILURES:
        print(f"provenance: FAIL ({len(FAILURES)} issue(s))")
        for failure in FAILURES:
            print(f"  - {failure}")
        return 1
    print("provenance: PASS")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
