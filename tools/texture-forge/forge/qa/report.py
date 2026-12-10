"""Measure a cooked candidate or its installed counterpart against one verified run."""

from __future__ import annotations

import hashlib
import json
import math
import os
import re
import shutil
import subprocess
from collections.abc import Iterable, Mapping
from dataclasses import dataclass
from pathlib import Path
from tempfile import TemporaryDirectory

from ..catalogue import Catalogue, _read_toml, background_binding, tomllib
from ..cook import dds
from ..cook.encode import _command, _decode_png, _packing_record
from ..generated import read_file, read_record
from ..paths import ForgePaths
from ..publish.receipt import destination
from . import gates

_SLOTS = {"albedo_texture": "colour", "normal_texture": "normal", "surface_texture": "surface"}
_PROVENANCE = "material-maker.provenance.json"


class _RoleError(ValueError):
    pass


@dataclass(frozen=True)
class ValidationPaths:
    forge: ForgePaths  # output_root is the cook directory, including cook.json.
    generated: Path
    packed: Path
    measurement: Path | None = None
    published: bool = False
    candidate: Publication | None = None


def _sha256(content: bytes) -> str:
    return hashlib.sha256(content).hexdigest()


@dataclass(frozen=True)
class Publication:
    catalogue: Catalogue
    files: dict[str, bytes]
    sources: dict[str, str]
    affected: set[str]
    changes: dict[str, str | None]

    def inventory(self) -> dict:
        return {"pack_id": self.catalogue.pack_id, "changes": self.changes,
                "files": {name: _sha256(content) for name, content in self.files.items()}}


def _receipt_textures(document, catalogue, read):
    materials = document["materials"]
    assets = document["material_assets"]
    if (document["schema_version"] != 2 or not materials or materials.keys() != assets.keys()
            or len(set(assets.values())) != len(assets)
            or re.fullmatch(r"[a-f0-9]{64}", document["source_lock_sha256"]) is None):
        raise ValueError(f"{_PROVENANCE}: inconsistent Material Maker receipt inventory")

    covered = set()
    for name, material_key in assets.items():
        material = catalogue.material(material_key)
        bindings = {_SLOTS[field]: material.appearance[field] for field in _SLOTS if field in material.appearance}
        if bindings.keys() != materials[name].keys():
            raise ValueError(f"{_PROVENANCE}: {name} has a different registered role inventory")
        for role, reference in bindings.items():
            owner, separator, key = reference.rpartition(":")
            texture = catalogue.textures.get(key)
            if (separator and owner != catalogue.pack_id) or texture is None or texture.role != role:
                raise ValueError(f"{_PROVENANCE}: {name}/{role} has no local texture binding")
            row = materials[name][role]
            relative = texture.source_relative.as_posix()
            if row["path"] != relative or row["sha256"] != _sha256(read(relative)):
                raise ValueError(f"{_PROVENANCE}: {name}/{role} provenance hash or path differs")
            if row["decision"] != "exact" and (row["decision"] != "adapted" or not row.get("reason")):
                raise ValueError(f"{_PROVENANCE}: {name}/{role} requires a recorded adaptation reason")
            covered.add(key)
    return covered


def _descriptor_path(kind, relative):
    return (kind == "sim.material" and relative.startswith("materials/") and relative.endswith(".toml")
            or kind == "sim.world" and relative.startswith("worlds/") and relative.endswith(".toml"))


def publication(root: Path, changes: Mapping[str, bytes | None]) -> Publication:
    """Inspect the complete pack after overlaying the candidate, without altering it."""
    files: dict[str, bytes] = {}

    def read(relative: str) -> bytes:
        if relative not in files:
            path = destination(root, relative)
            content = changes[relative] if relative in changes else path.read_bytes()
            if content is None:
                raise ValueError(f"{relative}: removal leaves a dangling pack reference")
            files[relative] = content
        return files[relative]

    def read_path(path: Path) -> bytes:
        return read(path.relative_to(root).as_posix())

    def read_toml(path: Path) -> dict:
        return tomllib.loads(read_path(path).decode("utf-8"))

    catalogue = Catalogue.read(root, read_path)
    _bindings(catalogue, ())
    manifest_path = root / "pack.toml"
    manifest = read_toml(manifest_path)
    registrations = manifest.get("assets", {})
    original = _read_toml(manifest_path).get("assets", {}) if "pack.toml" in changes else registrations

    overlay_paths, affected_materials = set(), set()
    for key, entry in registrations.items():
        # Every retained registration must have a descriptor, even if Forge does not cook it.
        relative = entry["descriptor"]
        read(relative)
        kind = entry["kind"]
        if _descriptor_path(kind, relative):
            overlay_paths.add(relative)
            changed = relative in changes or entry != original.get(key)
            if kind == "sim.material" and changed:
                affected_materials.add(key)
            if kind == "sim.world":
                world = read_toml(root / relative)
                palette = world.get("palette", {}).get("materials", {})
                for binding in palette.values():
                    owner, separator, asset_key = binding["asset"].rpartition(":")
                    if separator and owner != catalogue.pack_id:
                        continue
                    if asset_key not in catalogue.materials:
                        raise ValueError(f"{relative}: unresolved material {binding['asset']!r}")
                    if changed:
                        affected_materials.add(asset_key)
        if entry["kind"] != "colony.background":
            continue
        background = read_toml(root / relative)
        for layer in background["definition"]["layers"].values():
            reference = layer.get("texture")
            if reference is None:
                continue
            owner, separator, key = reference.rpartition(":")
            if separator and owner != catalogue.pack_id:
                continue
            if key not in catalogue.textures or catalogue.textures[key].role != "colour":
                raise ValueError(f"{relative}: dangling colour texture reference {reference!r}")

    sources, affected = {}, set()
    for key, binding in catalogue.textures.items():
        descriptor = binding.descriptor_path.relative_to(root).as_posix()
        source = binding.source_relative.as_posix()
        read(source)
        sources[key] = source
        if descriptor in changes or source in changes or registrations[key] != original.get(key):
            affected.add(key)

    if affected_materials:
        affected.update(_bindings(catalogue, tuple(sorted(affected_materials)))[0])

    installed_path = destination(root, _PROVENANCE)
    installed_receipt = json.loads(installed_path.read_bytes()) if installed_path.is_file() else None
    if _PROVENANCE in changes:
        replacement = json.loads(read(_PROVENANCE))
        affected.update(_receipt_textures(replacement, catalogue, read))
        if (installed_receipt is not None and installed_receipt["schema_version"] == 2
                and not installed_receipt["material_assets"].items() <= replacement["material_assets"].items()):
            raise ValueError(f"{_PROVENANCE}: replacement would drop installed Material Maker bindings")
        overlay_paths.add(_PROVENANCE)
    elif installed_receipt is not None and installed_receipt["schema_version"] != 1:
        _receipt_textures(json.loads(read(_PROVENANCE)), catalogue, read)

    known = {"pack.toml", *sources.values(), *overlay_paths,
             *(binding.descriptor_path.relative_to(root).as_posix() for binding in catalogue.textures.values())}
    old_overlays = {entry["descriptor"] for entry in original.values()
                    if _descriptor_path(entry["kind"], entry["descriptor"])}
    for relative, content in changes.items():
        destination(root, relative)
        if content is not None and relative not in known:
            raise ValueError(f"{relative}: replacement is not a registered texture or world/material descriptor")
        if content is None and relative.startswith(("materials/", "worlds/")) and relative not in old_overlays:
            raise ValueError(f"{relative}: removal is not a registered world/material descriptor")

    digests = {name: None if content is None else _sha256(content) for name, content in changes.items()}
    return Publication(catalogue, files, sources, affected, digests)


def _gate_version() -> str:
    return _sha256(Path(gates.__file__).read_bytes())


def _require_coverage(candidate: Publication, result: dict) -> None:
    if (candidate.catalogue.pack_id != result["pack_id"]
            or not candidate.affected.issubset(result["assets"])
            or result["inventory"]["measured"] != len(result["assets"])):
        raise ValueError("QA report does not cover the candidate texture inventory")
    for key, asset in result["assets"].items():
        source = candidate.sources.get(key)
        if (source is None or asset["dds"] != source or asset["dds_sha256"] != _sha256(candidate.files[source])
                or asset["role"] != candidate.catalogue.textures[key].role):
            raise ValueError(f"{key}: QA report does not match the candidate DDS binding")


def _nonnegative_number(value) -> bool:
    return (type(value) is int or (type(value) is float and math.isfinite(value))) and value >= 0


def verify_exception(path: Path, candidate: Publication, result: dict, *, approved_digest: str | None = None) -> dict:
    """Check a hash-scoped grant against the measured failures and candidate bytes."""
    if path.resolve() != path or (path.exists() and not path.is_file()):
        raise ValueError(f"{path}: expected a regular exception file")
    try:
        content = path.read_bytes()
    except FileNotFoundError as error:
        raise ValueError(f"{path}: exception file is missing") from error

    digest = _sha256(content)
    if approved_digest is not None and digest != approved_digest:
        raise ValueError(f"{path}: exception file changed since validation")
    try:
        grant = json.loads(content)
    except (ValueError, UnicodeError) as error:
        raise ValueError(f"{path}: malformed exception JSON: {error}") from error
    if (not isinstance(grant, dict) or not isinstance(grant.get("profile"), str) or not grant["profile"].strip()
            or type(grant.get("seed")) is not int or type(grant.get("steps")) is not int or grant["steps"] <= 0
            or not _nonnegative_number(grant.get("guidance"))):
        raise ValueError(f"{path}: malformed exception run metadata")

    gate_names = grant.get("gate_names")
    if not isinstance(gate_names, list) or any(not isinstance(name, str) or not name for name in gate_names):
        raise ValueError(f"{path}: exception gate_names must be a list of metric names")
    declared = set(gate_names)
    for gate in result["violations"]:
        if gate not in declared:
            raise ValueError(f"{path}: exception does not list violating gate {gate}")
    if result["errors"]:
        raise ValueError(f"{path}: exception cannot cover QA error {min(result['errors'])}")

    inventory = grant.get("inventory")
    if not isinstance(inventory, dict):
        raise ValueError(f"{path}: exception inventory must contain expected and measured counts")
    for count in ("expected", "measured"):
        if type(inventory.get(count)) is not int or inventory[count] != result["inventory"][count]:
            raise ValueError(f"{path}: exception inventory {count} count does not match the QA report")
    if inventory["expected"] != inventory["measured"]:
        raise ValueError(f"{path}: exception requires a fully measured inventory")

    rows = grant.get("rows")
    if not isinstance(rows, list):
        raise ValueError(f"{path}: exception rows must be a list")
    covered = set()
    hashes = {}
    for index, row in enumerate(rows, 1):
        if (not isinstance(row, dict)
                or any(not isinstance(row.get(field), str) or not row[field]
                       for field in ("asset", "role", "dds", "dds_sha256", "metric"))
                or type(row.get("mip")) is not int or row["mip"] <= 0
                or any(not _nonnegative_number(row.get(field)) for field in ("value", "limit", "ratio"))):
            raise ValueError(f"{path}: exception row {index} is malformed")

        asset, metric = row["asset"], row["metric"]
        source = candidate.sources.get(asset)
        if source is None:
            raise ValueError(f"{path}: {asset}: exception asset is not present in the candidate")
        role = candidate.catalogue.textures[asset].role
        if row["dds"] != source or row["role"] != role:
            raise ValueError(f"{path}: {asset}: exception DDS path or role does not match the candidate")
        if source not in hashes:
            hashes[source] = _sha256(candidate.files[source])
        if row["dds_sha256"] != hashes[source]:
            raise ValueError(f"{path}: {asset}: exception DDS hash does not match the candidate")
        if metric not in declared or metric not in gates.THRESHOLDS[role]:
            raise ValueError(f"{path}: {asset}: exception row has an invalid metric {metric}")
        covered.add((asset, metric))

    for asset, measurement in sorted(result["assets"].items()):
        failed = gates.check({"assets": {asset: measurement}}, thresholds=gates.THRESHOLDS)
        for gate in failed:
            if gate not in gates.THRESHOLDS.get(measurement["role"], {}):
                raise ValueError(f"{path}: {asset}: exception cannot cover QA error {gate}")
            if (asset, gate) not in covered:
                raise ValueError(f"{path}: {asset}: exception has no row for {gate}")

    missing = set(result["violations"]) - {metric for _, metric in covered}
    if missing:
        raise ValueError(f"{path}: exception has no row for {min(missing)}")

    return {"path": str(path), "sha256": digest, "gate_names": result["violations"]}


def verify_generation_report(path: Path, candidate: Publication, result: dict, *,
                             approved_digest: str | None = None) -> dict:
    """Check one signed generation report against the candidate and its QA run.

    The report is the approval unit for a cohort: it names the assets, records
    the generator identity and the measured inventory, and carries one signed
    disposition. Per-texture hashes stay in the cook record; the report is bound
    to the candidate by its publication inventory and gate version.
    """
    if path.resolve() != path or (path.exists() and not path.is_file()):
        raise ValueError(f"{path}: expected a regular generation report")
    try:
        content = path.read_bytes()
    except FileNotFoundError as error:
        raise ValueError(f"{path}: generation report is missing") from error

    digest = _sha256(content)
    if approved_digest is not None and digest != approved_digest:
        raise ValueError(f"{path}: generation report changed since validation")
    try:
        report = json.loads(content)
    except (ValueError, UnicodeError) as error:
        raise ValueError(f"{path}: malformed generation report JSON: {error}") from error
    if (not isinstance(report, dict) or report.get("schema_version") != 1
            or report.get("kind") != "generation-report"):
        raise ValueError(f"{path}: malformed generation report")

    cohort = report.get("cohort")
    if not isinstance(cohort, str) or not cohort.strip():
        raise ValueError(f"{path}: generation report needs a cohort name")
    assets = report.get("assets")
    if not isinstance(assets, list) or any(not isinstance(asset, str) or not asset for asset in assets):
        raise ValueError(f"{path}: generation report assets must be a list of names")
    if set(assets) != set(candidate.affected):
        raise ValueError(f"{path}: generation report asset coverage does not match the candidate")

    generator = report.get("generator")
    if (not isinstance(generator, dict) or type(generator.get("seed")) is not int
            or not isinstance(generator.get("model_profile"), str)
            or not isinstance(generator.get("recipe_sha256"), str) or not generator["recipe_sha256"]):
        raise ValueError(f"{path}: malformed generator identity")
    records = [entry["path"] for entry in result.get("input_records", ())
               if Path(entry["path"]).name == "generation.json"]
    if not records:
        raise ValueError(f"{path}: generation report has no generation record to bind")
    generation = json.loads(Path(records[0]).read_bytes())
    if (generator["seed"] != generation.get("seed")
            or generator["recipe_sha256"] != generation.get("recipe_sha256")):
        raise ValueError(f"{path}: generator identity does not match the generation record")

    failures = report.get("failures")
    if not isinstance(failures, list):
        raise ValueError(f"{path}: generation report failures must be a list")
    declared = set()
    for row in failures:
        if (not isinstance(row, dict) or not isinstance(row.get("asset"), str) or not row["asset"]
                or not isinstance(row.get("gate"), str) or not row["gate"]
                or not _nonnegative_number(row.get("ratio"))):
            raise ValueError(f"{path}: malformed generation report failure row")
        declared.add((row["asset"], row["gate"]))
    measured = set()
    for asset, measurement in result.get("assets", {}).items():
        for gate in gates.check({"assets": {asset: measurement}}, thresholds=gates.THRESHOLDS):
            measured.add((asset, gate))
    if declared != measured:
        raise ValueError(f"{path}: generation report failures do not match the measured QA rows")

    inventory = report.get("inventory")
    if (not isinstance(inventory, dict) or type(inventory.get("expected")) is not int
            or type(inventory.get("measured")) is not int
            or inventory["expected"] != result["inventory"]["expected"]
            or inventory["measured"] != result["inventory"]["measured"]):
        raise ValueError(f"{path}: generation report inventory does not match the QA report")
    if inventory["expected"] != inventory["measured"]:
        raise ValueError(f"{path}: generation report requires a fully measured inventory")
    if result["errors"]:
        raise ValueError(f"{path}: generation report cannot cover QA error {min(result['errors'])}")

    disposition = report.get("disposition")
    if (not isinstance(disposition, dict) or disposition.get("signed") is not True
            or not isinstance(disposition.get("reason"), str) or not disposition["reason"].strip()):
        raise ValueError(f"{path}: generation report needs one signed disposition")

    if report.get("publication") != candidate.inventory() | {"gate_version": _gate_version()}:
        raise ValueError(f"{path}: generation report is stale for this candidate")
    return {"path": str(path), "sha256": digest}


def persist(path: Path, candidate: Publication, result: dict) -> None:
    """Write an approval atomically so an interruption cannot leave a partial report."""
    _require_coverage(candidate, result)
    result["publication"] = candidate.inventory() | {"gate_version": _gate_version()}
    with TemporaryDirectory(prefix=".forge-qa-", dir=path.parent) as temporary:
        fresh = Path(temporary) / path.name
        fresh.write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
        fresh.replace(path)


def require_approval(root: Path, changes: Mapping[str, bytes | None], path: Path,
                     *, exception: Path | None = None, generation_report: Path | None = None) -> None:
    result = json.loads(path.read_bytes())
    try:
        if not isinstance(result, dict):
            raise ValueError(f"{path}: expected a passing QA report")
        violations = gates.check(result, thresholds=gates.THRESHOLDS)
        grant = result.get("exception", result.get("generation_report"))
        if (result.get("violations") != violations
                or (violations and (grant is None or not isinstance(grant, dict)))
                or (not violations and ("exception" in result or "generation_report" in result))):
            raise ValueError(f"{path}: expected a passing QA report")

        candidate = publication(root, changes)
        if result.get("publication") != candidate.inventory() | {"gate_version": _gate_version()}:
            raise ValueError(f"{path}: stale QA report for this candidate or gate version")
        _require_coverage(candidate, result)

        if violations:
            if "generation_report" in result:
                if generation_report is None:
                    raise ValueError(f"{path}: expected a passing QA report")
                approved = result["generation_report"]
                if approved.get("path") != str(generation_report):
                    raise ValueError(f"{path}: generation report path does not match the approval")
                if not isinstance(approved.get("sha256"), str):
                    raise ValueError(f"{path}: missing generation report digest in QA approval")
                if approved != verify_generation_report(
                        generation_report, candidate, result, approved_digest=approved["sha256"]):
                    raise ValueError(f"{path}: generation report does not match the QA approval")
            else:
                if exception is None:
                    raise ValueError(f"{path}: expected a passing QA report")
                if grant.get("path") != str(exception):
                    raise ValueError(f"{exception}: does not match the approved exception path")
                if not isinstance(grant.get("sha256"), str):
                    raise ValueError(f"{path}: missing exception digest in QA approval")
                if grant != verify_exception(exception, candidate, result, approved_digest=grant["sha256"]):
                    raise ValueError(f"{path}: exception coverage does not match the QA approval")

        identities = [result["measurement"], *result["input_records"],
                      *(asset["reference_file"] for asset in result["assets"].values())]
        for identity in identities:
            source = Path(identity["path"])
            if source.resolve() != source or _sha256(source.read_bytes()) != identity["sha256"]:
                raise ValueError(f"{source}: stale QA input or measurer")
    except (KeyError, TypeError) as error:
        raise ValueError(f"{path}: invalid publication inventory or QA report: {error}") from error


def _bindings(catalogue: Catalogue, materials: tuple[str, ...],
              backgrounds: tuple[str, ...] = ()) -> tuple[set[str], dict[str, set[float]]]:
    keys = set() if materials or backgrounds else set(catalogue.textures)
    for name in backgrounds:
        key, _ = background_binding(catalogue, name)
        keys.add(key)
    roughness: dict[str, set[float]] = {}
    for ident in (materials if materials or backgrounds else catalogue.materials):
        material = catalogue.material(ident)
        for slot, role in _SLOTS.items():
            reference = material.appearance.get(slot)
            if reference is None:
                continue
            owner, separator, key = reference.rpartition(":")
            if separator and owner != catalogue.pack_id:
                continue
            if key not in catalogue.textures or catalogue.textures[key].role != role:
                raise _RoleError(f"{material.path}: {slot} needs a local {role} binding for {reference!r}")
            keys.add(key)
            if role == "surface":
                value = material.appearance.get("roughness", 1.0)
                if type(value) not in (int, float) or not 0 <= value <= 1:
                    raise ValueError(f"{material.path}: roughness must be between 0 and 1")
                roughness.setdefault(key, set()).add(float(value))
    return keys, roughness


def _levels_match(levels, info: dds.DdsInfo) -> bool:
    return (isinstance(levels, list) and len(levels) == info.mip_count
            and all(isinstance(level, dict) and (level.get("width"), level.get("height")) == extent
                    for level, extent in zip(levels, info.levels)))


def _measure(binary: str, info: dds.DdsInfo, rgba: bytes, content: bytes, arguments: list[str]) -> list[dict]:
    with TemporaryDirectory(prefix="forge-measure-") as temporary:
        source = Path(temporary) / "source.rgba"
        texture = Path(temporary) / "texture.dds"
        source.write_bytes(rgba)
        texture.write_bytes(content)
        result = subprocess.run(
            [binary, *arguments, "--source-rgba", source.name, "--dds", texture.name],
            cwd=temporary, capture_output=True, check=False,
        )
    if result.returncode:
        raise ValueError(f"measurement exited {result.returncode}: {result.stderr.decode(errors='replace').strip()}")

    levels = json.loads(result.stdout)
    if not _levels_match(levels, info):
        raise ValueError("measurement returned an invalid mip inventory")
    return levels


def _matching_levels(previous, asset: dict, info: dds.DdsInfo) -> list[dict] | None:
    if not isinstance(previous, dict) or previous.get("errors") != {}:
        return None

    match_fields = ("role", "dds", "dds_sha256", "source", "source_sha256", "measurement_input")
    if any(previous.get(field) != asset[field] for field in match_fields):
        return None

    levels = previous.get("levels")
    return levels if _levels_match(levels, info) else None


def render(paths: ValidationPaths, *, materials: Iterable[str], backgrounds: Iterable[str] = (),
           prior: dict | None = None) -> dict:
    """Return the registered inventory, verified provenance and native per-level metrics."""
    forge = paths.forge
    selected = tuple(materials)
    report = {"pack_id": None, "inventory": {"expected": 0, "measured": 0}, "assets": {}, "errors": {}}
    try:
        catalogue = Catalogue.load(forge) if paths.candidate is None else paths.candidate.catalogue
        keys, roughness = _bindings(catalogue, selected, tuple(backgrounds))
        if paths.candidate is not None and selected:
            _, roughness = _bindings(catalogue, ())
    except _RoleError as error:
        report["errors"]["role"] = str(error)
        return report
    except (OSError, TypeError, ValueError, KeyError, RuntimeError) as error:
        report["errors"]["inventory"] = str(error)
        return report

    report["pack_id"] = catalogue.pack_id
    report["inventory"]["expected"] = len(keys)
    try:
        generation_path = paths.generated / "generation.json"
        generation_hash = _sha256(generation_path.read_bytes())
        generated = read_record(paths.generated, catalogue.pack_id)
        if _sha256(generation_path.read_bytes()) != generation_hash:
            raise ValueError(f"{generation_path}: changed while opening the run")
        records = [{"path": str(generation_path), "sha256": generation_hash}]
        packing = None
        if any(catalogue.textures[key].role == "surface" for key in keys):
            packing_path = paths.packed / "packing.json"
            packing_hash = _sha256(packing_path.read_bytes())
            packing = _packing_record(paths.packed, catalogue.pack_id, generation_hash)
            if _sha256(packing_path.read_bytes()) != packing_hash:
                raise ValueError(f"{packing_path}: changed while opening the run")
            records.append({"path": str(packing_path), "sha256": packing_hash})
    except (OSError, ValueError, RuntimeError) as error:
        report["errors"]["reference"] = str(error)
        return report

    try:
        receipt_path = forge.output_root / "cook.json"
        receipt_bytes = receipt_path.read_bytes()
        receipt = json.loads(receipt_bytes)
        records.append({"path": str(receipt_path), "sha256": _sha256(receipt_bytes)})
        if (not isinstance(receipt, dict) or type(receipt.get("schema_version")) is not int
                or receipt["schema_version"] != 1 or receipt.get("pack_id") != catalogue.pack_id
                or receipt.get("generation_sha256") != generation_hash
                or not isinstance(receipt.get("assets"), dict)
                or not isinstance(receipt.get("encoder"), str) or not receipt["encoder"].strip()):
            raise ValueError(f"{receipt_path}: invalid cook receipt for this generation run")
        if not selected and receipt["assets"].keys() != keys:
            report["errors"]["inventory"] = "cook receipt does not match the registered texture keys"
    except (OSError, ValueError) as error:
        report["errors"]["inventory"] = str(error)
        return report

    binary = shutil.which(str(paths.measurement) if paths.measurement is not None else
                          os.environ.get("TEXTURE_FORGE_MEASURE", "texture_forge_mips_tests"))
    if binary is None:
        report["errors"]["measurement"] = "texture_forge_mips_tests is unavailable; build it or pass --measure"
    else:
        binary_path = Path(binary).resolve()
        binary = str(binary_path)
        report["measurement"] = {"path": binary, "sha256": _sha256(binary_path.read_bytes())}

    report["input_records"] = records
    report["generation_sha256"] = generation_hash
    report["generation"] = {key: generated[key] for key in ("mode", "seed", "model", "samples") if key in generated}
    prior_assets = {}
    if prior is not None:
        report["reused_measurements"] = 0
        if (prior.get("errors") == {} and prior.get("pack_id") == report["pack_id"]
                and prior.get("measurement") == report.get("measurement")
                and isinstance(prior.get("assets"), dict)):
            prior_assets = prior["assets"]

    for key in sorted(keys):
        binding = catalogue.textures[key]
        asset = {"role": binding.role, "encoder": receipt["encoder"], "cooker_revision": receipt["schema_version"],
                 "errors": {}}
        report["assets"][key] = asset
        entry = receipt["assets"].get(key)
        relative = binding.source_relative.as_posix()
        if not isinstance(entry, dict) or entry.get("path") != relative:
            asset["errors"]["inventory"] = f"missing cook receipt entry for {relative}"
            continue
        if entry.get("role") != binding.role:
            asset["errors"]["role"] = f"{relative}: cook receipt disagrees with the descriptor"
            continue

        try:
            if paths.candidate is not None:
                asset["dds"] = paths.candidate.sources[key]
                dds_path = forge.pack_root / asset["dds"]
                content = paths.candidate.files[asset["dds"]]
            else:
                root = forge.pack_root if paths.published else forge.output_root
                dds_path = root / relative
                if not dds_path.is_relative_to(root) or dds_path.resolve() != dds_path:
                    raise ValueError(f"{dds_path}: invalid DDS path or symlink")
                asset["dds"] = dds_path.relative_to(root).as_posix()
                content = dds_path.read_bytes()
            info = dds.parse(content)
        except (OSError, ValueError, KeyError) as error:
            asset["errors"]["dds"] = str(error)
            continue
        if info.dxgi != dds.DXGI[binding.role]:
            asset["errors"]["role"] = f"{dds_path}: DDS DXGI {info.dxgi} is not {binding.role}"
            continue
        dds_hash = _sha256(content)
        if dds_hash != entry.get("dds_sha256"):
            asset["errors"]["dds"] = f"{dds_path}: DDS hash does not match the cook receipt"
            continue
        asset.update(width=info.width, height=info.height, dxgi=info.dxgi, level_count=info.mip_count,
                     payload_bytes=info.payload_length, dds_sha256=dds_hash)

        try:
            png = binding.input_relative.as_posix()
            source = (read_file(paths.packed, packing, png) if binding.role == "surface"
                      else read_file(paths.generated, generated, png))
            source_hash = _sha256(source)
            if source_hash != entry.get("input_sha256"):
                raise ValueError(f"{png}: source hash does not match the cook receipt")
            rgba = _decode_png(source, png)
            if rgba.shape[:2] != (info.height, info.width):
                raise ValueError(f"{png}: source dimensions do not match the DDS")
            asset.update(source=png, source_sha256=source_hash)
            source_dir = paths.packed if binding.role == "surface" else paths.generated
            asset["reference_file"] = {"path": str(source_dir / png), "sha256": source_hash}
        except (OSError, ValueError, RuntimeError) as error:
            asset["errors"]["reference"] = str(error)
            continue

        if binary is None:
            asset["errors"]["measurement"] = report["errors"]["measurement"]
            continue

        surface_roughness = sorted(roughness.get(key, set()))
        arguments = ["--measure", *_command(binary, binding.role, info.width, info.height)[1:],
                     *(arg for value in surface_roughness for arg in ("--roughness", str(value)))]
        rgba_bytes = rgba.tobytes()
        asset["measurement_input"] = {"arguments": arguments, "rgba_sha256": _sha256(rgba_bytes)}
        try:
            levels = _matching_levels(prior_assets.get(key), asset, info)
            if levels is None:
                levels = _measure(binary, info, rgba_bytes, content, arguments)
            else:
                report["reused_measurements"] += 1

            # Keep the complete native level records, including versioned qualification metrics.
            asset["levels"] = levels
            asset["alpha_coverage"] = levels[0].get("alpha_coverage")
            report["inventory"]["measured"] += 1
        except (OSError, ValueError) as error:
            asset["errors"]["measurement"] = str(error)

    if binary is not None and _sha256(Path(binary).read_bytes()) != report["measurement"]["sha256"]:
        report["errors"]["measurement"] = f"{binary}: changed while taking measurements"
    return report
