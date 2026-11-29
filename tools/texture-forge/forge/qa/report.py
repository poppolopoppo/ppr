"""Measure a cooked candidate or its installed counterpart against one verified run."""

import hashlib
import json
import os
import shutil
import subprocess
from collections.abc import Iterable
from dataclasses import dataclass
from pathlib import Path
from tempfile import TemporaryDirectory

from ..catalogue import Catalogue, _read_toml
from ..cook import dds
from ..cook.encode import _command, _decode_png, _packing_record
from ..generated import read_file, read_record
from ..paths import ForgePaths

_SLOTS = {"albedo_texture": "colour", "normal_texture": "normal", "surface_texture": "surface"}


class _RoleError(ValueError):
    pass


@dataclass(frozen=True)
class ValidationPaths:
    forge: ForgePaths  # output_root is the cook directory, including cook.json.
    generated: Path
    packed: Path
    measurement: Path | None = None
    published: bool = False


def _sha256(content: bytes) -> str:
    return hashlib.sha256(content).hexdigest()


def _bindings(catalogue: Catalogue, materials: tuple[str, ...]) -> tuple[set[str], dict[str, set[float]]]:
    keys = set() if materials else set(catalogue.textures)
    roughness: dict[str, set[float]] = {}
    for ident in materials or catalogue.materials:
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


def _measure(binary: str, role: str, info: dds.DdsInfo, rgba, content: bytes, roughness: set[float]) -> list[dict]:
    with TemporaryDirectory(prefix="forge-measure-") as temporary:
        source = Path(temporary) / "source.rgba"
        texture = Path(temporary) / "texture.dds"
        source.write_bytes(rgba.tobytes())
        texture.write_bytes(content)
        command = _command(binary, role, info.width, info.height)
        result = subprocess.run(
            [binary, "--measure", *command[1:], "--source-rgba", source.name, "--dds", texture.name,
             *(arg for value in sorted(roughness) for arg in ("--roughness", str(value)))],
            cwd=temporary, capture_output=True, check=False,
        )
    if result.returncode:
        raise ValueError(f"measurement exited {result.returncode}: {result.stderr.decode(errors='replace').strip()}")

    levels = json.loads(result.stdout)
    if (not isinstance(levels, list) or len(levels) != info.mip_count
            or any(not isinstance(level, dict) or (level.get("width"), level.get("height")) != extent
                   for level, extent in zip(levels, info.levels))):
        raise ValueError("measurement returned an invalid mip inventory")
    return levels


def render(paths: ValidationPaths, *, materials: Iterable[str]) -> dict:
    """Return the registered inventory, verified provenance and native per-level metrics."""
    forge = paths.forge
    selected = tuple(materials)
    report = {"pack_id": None, "inventory": {"expected": 0, "measured": 0}, "assets": {}, "errors": {}}
    try:
        catalogue = Catalogue.load(forge)
        keys, roughness = _bindings(catalogue, selected)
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
        packing = (_packing_record(paths.packed, catalogue.pack_id, generation_hash)
                   if any(catalogue.textures[key].role == "surface" for key in keys) else None)
    except (OSError, ValueError, RuntimeError) as error:
        report["errors"]["reference"] = str(error)
        return report

    try:
        receipt_path = forge.output_root / "cook.json"
        receipt = json.loads(receipt_path.read_bytes())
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
        binary = str(Path(binary).resolve())

    report["generation_sha256"] = generation_hash
    report["generation"] = {key: generated[key] for key in ("mode", "seed", "model", "samples") if key in generated}
    for key in sorted(keys):
        binding = catalogue.textures[key]
        asset = {"role": binding.role, "encoder": receipt["encoder"], "cooker_revision": receipt["schema_version"],
                 "errors": {}}
        report["assets"][key] = asset
        entry = receipt["assets"].get(key)
        relative = f"textures/{binding.source_basename}"
        if not isinstance(entry, dict) or entry.get("path") != relative:
            asset["errors"]["inventory"] = f"missing cook receipt entry for {relative}"
            continue
        if entry.get("role") != binding.role:
            asset["errors"]["role"] = f"{relative}: cook receipt disagrees with the descriptor"
            continue

        try:
            root = forge.pack_root if paths.published else forge.output_root
            dds_path = root / (_read_toml(binding.descriptor_path)["source"] if paths.published else relative)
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
            png = Path(relative).with_suffix(".png").as_posix()
            source = (read_file(paths.packed, packing, png) if binding.role == "surface"
                      else read_file(paths.generated, generated, png))
            source_hash = _sha256(source)
            if source_hash != entry.get("input_sha256"):
                raise ValueError(f"{png}: source hash does not match the cook receipt")
            rgba = _decode_png(source, png)
            if rgba.shape[:2] != (info.height, info.width):
                raise ValueError(f"{png}: source dimensions do not match the DDS")
            asset.update(source=png, source_sha256=source_hash)
        except (OSError, ValueError, RuntimeError) as error:
            asset["errors"]["reference"] = str(error)
            continue

        if binary is None:
            asset["errors"]["measurement"] = report["errors"]["measurement"]
            continue
        try:
            levels = _measure(binary, binding.role, info, rgba, content, roughness.get(key, set()))
            # Keep the complete native level records, including versioned qualification metrics.
            asset["levels"] = levels
            asset["alpha_coverage"] = levels[0].get("alpha_coverage")
            report["inventory"]["measured"] += 1
        except (OSError, ValueError) as error:
            asset["errors"]["measurement"] = str(error)

    return report
