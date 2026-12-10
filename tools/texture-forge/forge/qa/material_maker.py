"""Verify Material Maker provenance against the bindings in an installed pack."""

import hashlib
import json
from pathlib import Path
from tempfile import TemporaryDirectory

import numpy as np
from PIL import Image

from ..catalogue import Catalogue, _pack_path
from ..cook import dds
from ..publish.receipt import require_no_pending
from .preview import build_data, decode_dds, decode_normal, render_html


_FIELDS = {
    "colour": "albedo_texture",
    "normal": "normal_texture",
    "surface": "surface_texture",
}


def audit_installed(pack_root: Path, lock_bytes: bytes) -> dict:
    """Verify all material roles in the lock, without substituting files by stem."""
    root = pack_root.resolve()
    require_no_pending(root)
    catalogue = Catalogue.read(root, Path.read_bytes)
    source_lock = json.loads(lock_bytes)
    receipt = json.loads(_pack_path(root, "material-maker.provenance.json", str(root)).read_bytes())

    if source_lock.get("schema_version") != 1 or receipt.get("schema_version") != 2:
        raise ValueError("expected Material Maker source lock v1 and installed provenance v2")
    if receipt["source_lock_sha256"] != hashlib.sha256(lock_bytes).hexdigest():
        raise ValueError("installed provenance does not match the source lock")

    references = source_lock["materials"]
    installed = receipt["materials"]
    if not references or references.keys() != installed.keys():
        raise ValueError("installed provenance must cover the exact locked material inventory")
    if "material_assets" in receipt and receipt["material_assets"] != {
        name: row["asset_key"] for name, row in references.items()
    }:
        raise ValueError("installed provenance names different material assets than the source lock")

    materials = {}
    checked_payloads = {}
    for name, reference in sorted(references.items()):
        appearance = catalogue.material(reference["asset_key"]).appearance
        bound = {role: appearance[field] for role, field in _FIELDS.items() if field in appearance}
        recorded = installed[name]
        source_roles = reference["runtime_roles"]
        if bound.keys() != recorded.keys() or not source_roles.keys() <= bound.keys():
            raise ValueError(f"{name}: installed material roles disagree with provenance")

        materials[name] = {}
        for role, key in sorted(bound.items()):
            owner, separator, asset_key = key.rpartition(":")
            if separator and owner != catalogue.pack_id:
                raise ValueError(f"{name}: audit requires a local {role} binding")
            binding = catalogue.textures[asset_key]
            row = recorded[role]
            relative = binding.source_relative.as_posix()
            if binding.role != role or relative != row["path"]:
                raise ValueError(f"{name}/{role}: installed binding disagrees with provenance")

            if relative not in checked_payloads:
                content = binding.source_path.read_bytes()
                checked_payloads[relative] = (hashlib.sha256(content).hexdigest(), dds.parse(content))
            digest, info = checked_payloads[relative]
            if digest != row["sha256"] or info.dxgi != dds.DXGI[role]:
                raise ValueError(f"{name}/{role}: installed DDS disagrees with provenance")

            decision = row["decision"]
            if decision == "exact":
                if role not in source_roles or digest != source_roles[role]["sha256"]:
                    raise ValueError(f"{name}/{role}: exact adoption differs from the locked source")
            elif decision != "adapted" or not row.get("reason"):
                raise ValueError(f"{name}/{role}: adaptation must specify a reason")

            materials[name][role] = {
                "texture": asset_key,
                "path": relative,
                "sha256": digest,
                "size": [info.width, info.height],
                "mips": info.mip_count,
                "decision": decision,
            }

    registered = {binding.source_path for binding in catalogue.textures.values()}
    unregistered = [
        path.relative_to(root).as_posix()
        for path in (root / "textures").rglob("*.dds")
        if path not in registered
    ]
    return {
        "status": "pass",
        "scope": "installed",
        "pack_id": catalogue.pack_id,
        "source_lock_sha256": receipt["source_lock_sha256"],
        "materials": materials,
        "unregistered_dds": sorted(unregistered),
    }


def _audit_archive(source_lock: dict, archive: Path) -> int:
    root = archive.resolve()
    files = dict(source_lock["evidence"])
    reference_pack = _pack_path(root, source_lock["reference_pack"], "reference pack")

    def add(entry, prefix=""):
        relative = f"{prefix}{entry['path']}"
        digest = entry["sha256"]
        if files.setdefault(relative, digest) != digest:
            raise ValueError(f"{relative}: conflicting source lock hashes")

    for graph in source_lock["graphs"].values():
        add(graph["raw"])
        add(graph["export"])
    for material in source_lock["materials"].values():
        add(material["record"])
        for plane in material["maps"].values():
            add(plane)
        prefix = reference_pack.relative_to(root).as_posix() + "/"
        for texture in material["reference_dds"].values():
            add(texture, prefix)

    for relative, expected in sorted(files.items()):
        data = _pack_path(root, relative, "Material Maker source archive").read_bytes()
        if hashlib.sha256(data).hexdigest() != expected:
            raise ValueError(f"{relative}: source archive hash differs from the lock")
    return len(files)


def _pixel_delta(installed, reference):
    if installed.shape != reference.shape:
        return {"installed_shape": list(installed.shape), "reference_shape": list(reference.shape)}
    delta = np.abs(installed.astype(np.int16) - reference.astype(np.int16))
    return {"max_code_delta": int(delta.max()), "mean_code_delta": float(delta.mean()),
            "different_samples": int(np.count_nonzero(delta))}


def _compare_archive_pixels(report, lock, pack_root, archive):
    root = archive.resolve()
    reference_pack = _pack_path(root, lock["reference_pack"], "reference pack")
    for name, roles in report["materials"].items():
        source = lock["materials"][name]
        for role, installed in roles.items():
            locked = source["runtime_roles"].get(role)
            if not locked or "path" not in locked:
                continue
            reference = _pack_path(reference_pack, locked["path"], "locked DDS")
            actual = _pack_path(pack_root, installed["path"], "installed DDS")
            pixels = np.asarray(decode_dds(actual, role))
            target = np.asarray(decode_dds(reference, role))
            installed["reference_dds_pixels"] = _pixel_delta(pixels, target)
            if role == "surface":
                planes = {}
                for index, plane in enumerate(("ao", "roughness", "height")):
                    if plane not in source["maps"]:
                        continue
                    file = _pack_path(root, source["maps"][plane]["path"], "locked source plane")
                    with Image.open(file) as image:
                        planes[plane] = _pixel_delta(pixels[..., index], np.asarray(image.convert("L")))
                if planes:
                    installed["lossless_source_pixels"] = planes
                continue

            plane = "albedo" if role == "colour" else "normal"
            if plane in source["maps"]:
                file = _pack_path(root, source["maps"][plane]["path"], "locked source plane")
                if role == "normal":
                    pixels = np.asarray(decode_normal(Image.fromarray(pixels)))
                with Image.open(file) as image:
                    installed["lossless_source_pixels"] = _pixel_delta(pixels[..., :3], np.asarray(image.convert("RGB")))


def write_audit(pack_root: Path, lock_path: Path, output: Path, source_archive: Path | None) -> None:
    destination = output.resolve()
    if destination.is_relative_to(pack_root.resolve()) or (
        source_archive is not None and destination.is_relative_to(source_archive.resolve())
    ):
        raise ValueError("audit output must be outside the installed pack and source archive")

    lock_bytes = lock_path.read_bytes()
    lock = json.loads(lock_bytes)
    report = audit_installed(pack_root, lock_bytes)
    if source_archive is not None:
        report["archive_files_verified"] = _audit_archive(lock, source_archive)
        _compare_archive_pixels(report, lock, pack_root.resolve(), source_archive)
        report["scope"] = "installed+archive-hashes"

    keys = [row["asset_key"] for row in lock["materials"].values()]
    data = build_data(pack_root, keys, exact=True)
    if {row["name"] for row in data["materials"]} != {key.removeprefix("material_") for key in keys}:
        raise ValueError("preview did not resolve the exact Material Maker inventory")
    html = render_html(data | {"source_lock_sha256": report["source_lock_sha256"]}).encode("utf-8")
    report["preview"] = {"path": "preview.html", "sha256": hashlib.sha256(html).hexdigest(),
                         "materials": len(data["materials"])}

    output.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(prefix=".forge-audit-", dir=output) as temporary:
        preview = Path(temporary) / "preview.html"
        preview.write_bytes(html)
        fresh = Path(temporary) / "audit.json"
        fresh.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
        preview.replace(output / "preview.html")
        fresh.replace(output / "audit.json")
