"""Verify sealed inputs and export a complete, explicitly selected map inventory."""

import hashlib
import json
import re
from pathlib import Path
from tempfile import TemporaryDirectory

from ..catalogue import _pack_path
from .maps import ROLES, BlenderMaps, normalize
from .renderer import render_graphs


def _sha(data):
    return hashlib.sha256(data).hexdigest()


def _read_locked(root, entry):
    path = _pack_path(root, entry["path"], "Material Maker source archive")
    if path.resolve() != path or not path.is_file():
        raise ValueError(f"{path}: expected a regular archived file without symlinks")
    content = path.read_bytes()
    if _sha(content) != entry["sha256"]:
        raise ValueError(f"{path}: source archive hash differs from the lock")
    return content


def _graph_dependencies(recipe):
    result = {str(recipe["source_id"])}
    for field in ("blend", "blends", "layers"):
        entries = [recipe[field]] if field == "blend" and field in recipe else recipe.get(field, [])
        for layer in entries:
            result.add(str(layer["source_id"]))
            if "mask" in layer:
                result.add(str(layer["mask"]["source_id"]))
    if "metallic_from_mask" in recipe:
        result.add(str(recipe["metallic_from_mask"]["source_id"]))
    return result


def export(lock_path: Path, recipes: Path, archive: Path, out: Path, requested: list[str]) -> dict:
    lock_path, recipes, archive = (path.resolve(strict=True) for path in (lock_path, recipes, archive))
    if out.is_symlink():
        raise ValueError("Material Maker export destination must not be a symlink")
    out = out.resolve()
    protected = [recipes, archive, lock_path]
    for parent in lock_path.parents:
        if (parent / ".git").exists():
            protected.append((parent / "assets").resolve())
            break
    if any(out.is_relative_to(path) or path.is_relative_to(out) for path in protected) or out.exists():
        raise ValueError("Material Maker export destination must be a fresh scratch directory")

    lock_data = lock_path.read_bytes()
    reference_data = (recipes / "reference.json").read_bytes()
    settings_data = (recipes / "release.json").read_bytes()
    lock = json.loads(lock_data)
    reference = json.loads(reference_data)
    settings = json.loads(settings_data)
    if any(doc.get("schema_version") != 1 for doc in (lock, reference, settings)):
        raise ValueError("expected Material Maker source lock, reference recipes and release settings v1")
    if _sha(reference_data) != lock["evidence"]["kb/community-map.json"]:
        raise ValueError("reference recipes differ from the source lock")
    inventory, sources = reference["materials"], lock["materials"]
    if inventory.keys() != sources.keys() or not inventory:
        raise ValueError("source lock and recipes must describe the same material inventory")

    selected = list(dict.fromkeys(requested or inventory))
    unknown = set(selected) - inventory.keys()
    if unknown:
        raise ValueError(f"unknown recipe: {', '.join(sorted(unknown))}")
    if any(re.fullmatch(r"[a-z0-9_]+", name) is None for name in selected):
        raise ValueError("Material Maker recipe keys must be lowercase ASCII identifiers")
    size = settings["size"]
    if type(size) is not int or size < 32 or size > 4096 or size & (size - 1):
        raise ValueError("Material Maker size must be a power of two from 32 to 4096")
    spatial = set(settings["spatial_emission"])
    omissions = settings.get("omitted_donor_planes", {})
    if (spatial | omissions.keys()) - inventory.keys():
        raise ValueError("release settings refer to an unknown Material Maker recipe")

    graph_records = {}
    graphs = {}
    for name in selected:
        recipe, locked = inventory[name], sources[name]
        dependencies = _graph_dependencies(recipe)
        if (str(recipe["source_id"]) != locked["source"] or recipe["seed"] != locked["seed"]
                or set(locked["dependencies"]) != dependencies):
            raise ValueError(f"{name}: graph identities differ from the source lock")
        for role in sorted(set(locked["fallback_channels"]) & set(ROLES)):
            _read_locked(archive, locked["maps"][role])
        for graph_id in sorted(dependencies - graphs.keys()):
            if re.fullmatch(r"[0-9]+", graph_id) is None:
                raise ValueError(f"{graph_id}: invalid Material Maker graph identifier")
            graph = lock["graphs"][graph_id]
            _read_locked(archive, graph["raw"])
            _read_locked(archive, graph["export"])
            if not graph.get("license") or not graph.get("author"):
                raise ValueError(f"graph {graph_id}: require license and author provenance")
            graphs[graph_id] = archive / graph["export"]["path"]
            graph_records[graph_id] = graph
        if locked["seed_applied"]:
            graph = graph_records[locked["source"]]["export"]
            if json.loads(_read_locked(archive, graph)).get("seed_int") != recipe["seed"]:
                raise ValueError(f"{name}: sealed graph does not contain its declared seed")

    out.parent.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(prefix=".forge-material-maker-", dir=out.parent) as temp:
        workspace = Path(temp)
        raw = workspace / "raw"
        raw.mkdir()
        toolchain = render_graphs(graphs, raw, size)
        for graph in graph_records.values():
            _read_locked(archive, graph["export"])

        materials = {}
        candidate = workspace / "candidate"
        rendered = BlenderMaps(raw, graphs, size)
        for name in selected:
            recipe, locked = inventory[name], sources[name]
            maps = normalize(name, recipe, locked, rendered, lambda entry: _read_locked(archive, entry),
                             candidate, name in spatial, omissions.get(name, {}))
            materials[name] = {
                "asset_key": locked["asset_key"], "source": locked["source"],
                "seed": recipe["seed"], "seed_applied": locked["seed_applied"],
                "dependencies": locked["dependencies"], "recipe": recipe, "maps": maps,
                "emission": "spatial" if name in spatial else "unmasked",
                "omitted_donor_planes": omissions.get(name, {}),
            }
        receipt = {
            "schema_version": 1, "source_lock_sha256": _sha(lock_data),
            "reference_recipes_sha256": _sha(reference_data), "release_settings_sha256": _sha(settings_data),
            "toolchain": toolchain, "selection": selected, "inventory": list(inventory),
            "complete": set(selected) == inventory.keys(),
            "graphs": graph_records, "raw_map_hashes": rendered.files, "materials": materials,
        }
        (candidate / "export.json").write_text(json.dumps(receipt, indent=2) + "\n", encoding="utf-8")
        candidate.rename(out)
    return receipt
