"""Call the native encoder and cook registered assets into scratch DDS files."""

import hashlib
import json
import os
import shutil
import subprocess
from io import BytesIO
from pathlib import Path
from tempfile import TemporaryDirectory

import numpy as np
from PIL import Image

from ..catalogue import Catalogue
from ..generated import read_file, read_record
from . import dds

_NATIVE_ROLE = {"colour": "color", "normal": "normal", "surface": "arh"}


class EncodeError(RuntimeError):
    """The input or native encoder did not produce a valid payload."""


def _find_encoder(executable: Path | None = None) -> str:
    name = str(executable) if executable is not None else os.environ.get(
        "TEXTURE_FORGE_ENCODER", "texture_forge_encode",
    )
    resolved = shutil.which(name)
    if resolved is None:
        raise EncodeError(f"texture_forge_encode is unavailable: {name!r}; build the opt-in target or set --encoder")
    return str(Path(resolved).resolve())


def _run(command: list[str], content: bytes = b"") -> bytes:
    try:
        result = subprocess.run(command, input=content, capture_output=True, check=False)
    except OSError as error:
        raise EncodeError(f"cannot run texture_forge_encode: {error}") from error

    if result.returncode != 0:
        diagnostic = result.stderr.decode(errors="replace").strip()
        raise EncodeError(f"texture_forge_encode failed (exit {result.returncode}): {diagnostic}")
    return result.stdout


def _command(executable: str, role: str, width: int, height: int) -> list[str]:
    if role not in _NATIVE_ROLE:
        raise EncodeError(f"unsupported texture role: {role!r}")
    return [executable, "--role", _NATIVE_ROLE[role], "--width", str(width), "--height", str(height)]


def _payload(rgba: np.ndarray, command: list[str]) -> bytes:
    height, width = rgba.shape[:2]
    size = dds.payload_length(width, height)
    result = _run(command, rgba.tobytes(order="C"))
    if len(result) != size:
        raise EncodeError(f"texture_forge_encode returned {len(result)} bytes; expected {size}")
    return result


def encode(rgba: np.ndarray, *, role: str) -> bytes:
    """Compress a logical RGBA8 base image, returning only the native BC payload."""
    if not isinstance(rgba, np.ndarray) or rgba.ndim != 3 or rgba.shape[2] != 4 or rgba.dtype != np.uint8:
        raise EncodeError("encoder input must be a uint8 HxWx4 array")

    height, width = rgba.shape[:2]
    return _payload(rgba, _command(_find_encoder(), role, width, height))


def _decode_png(content: bytes, relative: str) -> np.ndarray:
    with Image.open(BytesIO(content)) as image:
        if image.format != "PNG" or image.n_frames != 1 or image.mode not in ("RGB", "RGBA") or content[24] != 8:
            raise EncodeError(f"{relative}: expected a single 8-bit RGB or RGBA PNG")
        return np.asarray(image.convert("RGBA"), dtype=np.uint8)


def _packing_record(packed: Path, pack_id: str, generation_hash: str) -> dict:
    path = packed / "packing.json"
    record = json.loads(path.read_bytes())
    if (not isinstance(record, dict) or type(record.get("schema_version")) is not int
            or record["schema_version"] != 1 or record.get("pack_id") != pack_id
            or not isinstance(record.get("files"), dict)):
        raise EncodeError(f"{path}: invalid packing record for pack {pack_id!r}")
    if record.get("generation_sha256") != generation_hash:
        raise EncodeError(f"{path}: packed textures belong to a different generation run")
    return record


def cook(
    generated: Path, packed: Path, output: Path, catalogue: Catalogue, *, executable: Path | None = None,
) -> None:
    binary = _find_encoder(executable)
    version = _run([binary, "--version"]).decode("utf-8").strip()
    if not version:
        raise EncodeError("texture_forge_encode did not report its version")

    generation_path = generated / "generation.json"
    generation_hash = hashlib.sha256(generation_path.read_bytes()).hexdigest()
    record = read_record(generated, catalogue.pack_id)
    if hashlib.sha256(generation_path.read_bytes()).hexdigest() != generation_hash:
        raise EncodeError(f"{generation_path}: generation record changed while opening the run")
    bindings = sorted(catalogue.textures.values(), key=lambda binding: binding.key)
    packing = _packing_record(packed, catalogue.pack_id, generation_hash) if any(
        binding.role == "surface" for binding in bindings
    ) else None
    names = [binding.source_basename.casefold() for binding in bindings]
    if len(names) != len(set(names)):
        raise EncodeError("registered DDS sources must have distinct basenames")

    output.parent.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory(prefix=".forge-cook-", dir=output.parent) as temporary:
        candidate = Path(temporary) / "cooked"
        textures = candidate / "textures"
        textures.mkdir(parents=True)
        assets = {}
        for binding in bindings:
            relative = f"textures/{Path(binding.source_basename).with_suffix('.png').name}"
            content = (read_file(packed, packing, relative) if binding.role == "surface" else
                       read_file(generated, record, relative))
            rgba = _decode_png(content, relative)
            height, width = rgba.shape[:2]
            command = _command(binary, binding.role, width, height)
            header = dds.header(dds.DXGI[binding.role], width, height)
            data = header + _payload(rgba, command)
            (textures / binding.source_basename).write_bytes(data)
            assets[binding.key] = {
                "path": f"textures/{binding.source_basename}",
                "role": binding.role,
                "input_sha256": hashlib.sha256(content).hexdigest(),
                "dds_sha256": hashlib.sha256(data).hexdigest(),
                "command": command,
            }

        receipt = {
            "schema_version": 1, "pack_id": catalogue.pack_id, "generation_sha256": generation_hash,
            "encoder": version, "assets": assets,
        }
        (candidate / "cook.json").write_text(json.dumps(receipt, indent=2) + "\n", encoding="utf-8")
        if output.exists():
            output.rmdir()
        candidate.rename(output)
