"""Verify exported map receipts and resolve their registered Forge inputs."""

import hashlib
import io
import json
import re
from dataclasses import dataclass
from pathlib import Path

from PIL import Image

from ..catalogue import Catalogue, _pack_path
from ..cook.arh import ARH_PLANES
from ..run import _binding
from .exporter import _graph_dependencies
from .maps import ROLES


@dataclass(frozen=True)
class BuildInputs:
    materials: list[str]
    stems: list[str]
    masks: list[str]
    files: dict[str, bytes]
    provenance: dict


def _read_plane(root, name, role, entry):
    expected = f"materials/{name}/{role}.png"
    if entry["path"] != expected:
        raise ValueError(f"{name}/{role}: map path must match its registered export role")
    path = _pack_path(root, expected, "Material Maker export")
    content = path.read_bytes()
    if hashlib.sha256(content).hexdigest() != entry["sha256"]:
        raise ValueError(f"{path}: exported map hash differs from receipt")

    srgb = role in ("albedo", "emissive")
    rgb = srgb or role == "normal"
    if entry["color_space"] != ("srgb" if srgb else "linear"):
        raise ValueError(f"{path}: unexpected color space for {role}")
    try:
        with Image.open(io.BytesIO(content)) as image:
            if (image.format != "PNG" or image.n_frames != 1 or content[24] != 8
                    or image.mode != ("RGB" if rgb else "L")):
                raise ValueError(f"{path}: wrong 8-bit PNG plane type for {role}")
            width, height = image.size
            if ([width, height] != entry["size"] or width != height or width < 32 or width > 4096
                    or width & (width - 1)):
                raise ValueError(f"{path}: unsupported dimensions or export receipt dimension mismatch")
            if (srgb and "srgb" not in image.info) or (not srgb and (
                    "srgb" in image.info or image.info.get("gamma") != 1.0)):
                raise ValueError(f"{path}: PNG color space does not match the export role")
            image.load()
    except (OSError, Image.DecompressionBombError) as error:
        raise ValueError(f"{path}: cannot decode exported PNG") from error
    return content


def _check_graph_inventory(manifest, rows):
    dependencies = set()
    for name, row in rows.items():
        recipe = row["recipe"]
        expected = _graph_dependencies(recipe)
        if (row["source"] != str(recipe["source_id"]) or row["seed"] != recipe["seed"]
                or set(row["dependencies"]) != expected):
            raise ValueError(f"{name}: exported graph or seed identity differs from its recipe")
        dependencies.update(expected)

    graphs = manifest["graphs"]
    if graphs.keys() != dependencies:
        raise ValueError("Material Maker export receipt has an inconsistent graph inventory")

    for graph_id, graph in graphs.items():
        if not graph.get("author") or not graph.get("license"):
            raise ValueError(f"graph {graph_id}: missing author or license in export receipt")
        for variant in ("raw", "export"):
            if re.fullmatch(r"[a-f0-9]{64}", graph[variant]["sha256"]) is None:
                raise ValueError(f"graph {graph_id}: malformed {variant} digest in export receipt")


def read_build_inputs(catalogue: Catalogue, exports: Path, requested: list[str]) -> BuildInputs:
    archive = exports.resolve(strict=True)
    receipt = _pack_path(archive, "export.json", "Material Maker export").read_bytes()
    manifest = json.loads(receipt)
    rows = manifest["materials"]
    selection = manifest["selection"]
    inventory = manifest["inventory"]
    if (manifest["schema_version"] != 1 or not rows or len(selection) != len(rows)
            or set(selection) != rows.keys() or len(set(inventory)) != len(inventory)
            or not rows.keys() <= set(inventory)
            or manifest["complete"] is not (set(selection) == set(inventory))):
        raise ValueError("Material Maker export receipt has an inconsistent material inventory")

    _check_graph_inventory(manifest, rows)

    by_asset = {row["asset_key"]: name for name, row in rows.items()}
    if len(by_asset) != len(rows):
        raise ValueError("Material Maker export has multiple recipes for one pack material")
    chosen = list(dict.fromkeys(key if key in rows else by_asset.get(key, key) for key in requested or selection))
    if unknown := set(chosen) - rows.keys():
        raise ValueError(f"unexported material recipe: {', '.join(sorted(unknown))}")
    if not requested and not manifest["complete"]:
        raise ValueError("partial Material Maker exports require an explicit --material selection")

    files, surfaces = {}, {}
    source_paths = set()
    materials = []
    material_assets = {}
    for name in selection:
        if re.fullmatch(r"[a-z0-9_]+", name) is None:
            raise ValueError(f"{name!r}: invalid Material Maker recipe key")
        row = rows[name]
        maps = row["maps"]
        if maps.keys() != set(ROLES):
            raise ValueError(f"{name}: incomplete or unexpected export map inventory")
        if row["emission"] not in ("spatial", "unmasked"):
            raise ValueError(f"{name}: expected an explicit emission mask mode")
        planes = {role: _read_plane(archive, name, role, maps[role]) for role in ROLES}
        source_paths.update(plane["path"] for plane in maps.values())
        if any(maps[role]["size"] != maps["albedo"]["size"] for role in ROLES):
            raise ValueError(f"{name}: export map dimensions do not match")
        if name not in chosen:
            continue

        material = catalogue.material(row["asset_key"])
        materials.append(material.ident)
        material_assets[name] = material.ident
        bindings = (
            ("albedo", _binding(catalogue, material, "albedo_texture", "colour")),
            ("normal", _binding(catalogue, material, "normal_texture", "normal")),
            ("surface", _binding(catalogue, material, "surface_texture", "surface")),
        )
        if bindings[0][1] is None or bindings[1][1] is None:
            raise ValueError(f"{name}: a Material Maker material requires registered albedo and normal roles")
        for role, binding in bindings:
            if binding is None:
                if role == "surface" and row["emission"] == "spatial":
                    raise ValueError(f"{name}: a spatial emitter needs a registered surface binding")
                continue
            if role == "surface":
                stem = binding.key.removeprefix("arh_")
                spatial = row["emission"] == "spatial"
                if surfaces.setdefault(stem, spatial) != spatial:
                    raise ValueError(f"{binding.key}: shared surface has conflicting emission modes")
                inputs = {f"planes/{stem}/{plane}.png": planes[plane] for plane in ARH_PLANES}
            else:
                inputs = {binding.input_relative.as_posix(): planes[role]}
            for path, content in inputs.items():
                if files.setdefault(path, content) != content:
                    raise ValueError(f"{path}: conflicting maps for a shared texture")

    actual_paths = {path.relative_to(archive).as_posix() for path in archive.rglob("*")
                    if path.is_file() or path.is_symlink()}
    if actual_paths != source_paths | {"export.json"}:
        raise ValueError("Material Maker exports contain extra or missing files")
    scope = "targeted" if requested else "complete-export"
    provenance = {
        "scope": scope, "selection": chosen, "inventory": inventory,
        "export_sha256": hashlib.sha256(receipt).hexdigest(),
        "source_lock_sha256": manifest["source_lock_sha256"],
        "material_assets": material_assets,
    }
    return BuildInputs(materials, sorted(surfaces), sorted(stem for stem in surfaces if surfaces[stem]), files,
                       provenance)


def write_candidate(catalogue: Catalogue, inputs: BuildInputs, cooked: Path, candidate: Path) -> None:
    """Stage registered cooked maps and their installed receipt together."""
    assets = inputs.provenance["material_assets"]
    materials = {}
    for name, asset in sorted(assets.items()):
        material = catalogue.material(asset)
        roles = {}
        for field, role in (("albedo_texture", "colour"), ("normal_texture", "normal"),
                            ("surface_texture", "surface")):
            binding = _binding(catalogue, material, field, role)
            if binding is None:
                continue
            relative = binding.source_relative
            content = (cooked / relative).read_bytes()
            target = candidate / relative
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(content)
            roles[role] = {"path": relative.as_posix(), "sha256": hashlib.sha256(content).hexdigest(),
                           "decision": "adapted", "reason": "Forge cook from the sealed lossless export"}
        materials[name] = roles

    receipt = {"schema_version": 2, "source_lock_sha256": inputs.provenance["source_lock_sha256"],
               "export_sha256": inputs.provenance["export_sha256"], "material_assets": assets, "materials": materials}
    (candidate / "material-maker.provenance.json").write_text(json.dumps(receipt, indent=2) + "\n", encoding="utf-8")
