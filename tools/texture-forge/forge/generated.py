"""Read generated inputs against the inventory sealed by the generation run."""

import hashlib
import json
from pathlib import Path


def read_record(root: Path, pack_id: str) -> dict:
    path = root / "generation.json"
    record = json.loads(path.read_bytes())
    if (not isinstance(record, dict) or type(record.get("schema_version")) is not int
            or record["schema_version"] != 1 or record.get("pack_id") != pack_id
            or not isinstance(record.get("files"), dict)):
        raise ValueError(f"{path}: invalid generation record for pack {pack_id!r}")
    return record


def read_file(root: Path, record: dict, relative: str) -> bytes:
    path = root.joinpath(relative)
    if not path.is_relative_to(root) or ".." in Path(relative).parts or path.resolve() != path:
        raise ValueError(f"{relative}: generated file path escapes the run or uses a symlink")
    try:
        content = path.read_bytes()
    except FileNotFoundError as error:
        raise ValueError(f"{relative}: missing generated file") from error

    if hashlib.sha256(content).hexdigest() != record["files"].get(relative):
        raise ValueError(f"{relative}: hash does not match this generation run")
    return content
