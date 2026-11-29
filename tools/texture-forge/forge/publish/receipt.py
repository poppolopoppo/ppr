"""The portable, schema-1 process interruption receipt."""

import json
import os
import re
import stat
from collections.abc import Iterable
from dataclasses import asdict, dataclass
from pathlib import Path, PurePosixPath
from tempfile import TemporaryDirectory

PENDING_NAME = ".forge-pending.json"
STAGE_NAME = ".forge-stage"


@dataclass(frozen=True)
class Entry:
    path: str
    before_sha256: str | None
    after_sha256: str | None


@dataclass(frozen=True)
class Receipt:
    baseline_head: str
    entries: tuple[Entry, ...]


def require_no_pending(pack_root: Path) -> None:
    path = pack_root / PENDING_NAME
    if path.exists() or path.is_symlink():
        raise ValueError(f"{path}: pending receipt; run forge recover first")


def destination(pack_root: Path, relative: str) -> Path:
    parts = relative.split("/") if isinstance(relative, str) else ()
    if (not parts or any(
        part in ("", ".", "..") or part.endswith((" ", ".")) or re.search(r'[\x00-\x1f\\:*?"<>|]', part)
        or part.casefold() in (".git", PENDING_NAME, STAGE_NAME)
        for part in parts
    )):
        raise ValueError(f"{relative!r}: expected a portable pack-relative path")

    current = pack_root
    for index, part in enumerate(parts):
        current /= part
        try:
            mode = current.lstat().st_mode
        except FileNotFoundError:
            continue

        if stat.S_ISLNK(mode) or current.resolve() != current:
            raise ValueError(f"{relative}: symlinked destination component {part}")
        valid = stat.S_ISREG(mode) if index == len(parts) - 1 else stat.S_ISDIR(mode)
        if not valid:
            raise ValueError(f"{relative}: expected regular file and directory components")
    return current


def staging_dir(pack_root: Path) -> Path:
    directory = pack_root / STAGE_NAME
    directory.mkdir(exist_ok=True)
    if directory.is_symlink() or directory.resolve() != directory or not directory.is_dir():
        raise ValueError(f"{directory}: expected a real staging directory")
    if directory.stat().st_dev != pack_root.stat().st_dev:
        raise ValueError(f"{directory}: staging must be on the pack's volume")
    return directory


def _validate(pack_root: Path, baseline_head: str, entries: Iterable[Entry]) -> Receipt:
    if not isinstance(baseline_head, str) or re.fullmatch(r"(?:[0-9a-f]{40}|[0-9a-f]{64})", baseline_head) is None:
        raise ValueError("baseline_head must be a full lowercase Git commit ID")

    seen = set()
    ordered = []
    for entry in entries:
        destination(pack_root, entry.path)
        key = entry.path.casefold()
        if key in seen:
            raise ValueError(f"duplicate receipt path: {entry.path}")
        for digest in (entry.before_sha256, entry.after_sha256):
            if digest is not None and (not isinstance(digest, str) or re.fullmatch(r"[0-9a-f]{64}", digest) is None):
                raise ValueError(f"{entry.path}: expected a lowercase SHA-256 digest or null")
        if entry.before_sha256 == entry.after_sha256:
            raise ValueError(f"{entry.path}: receipt entry has no byte change")

        seen.add(key)
        ordered.append(entry)
    for entry in ordered:
        if any(parent.as_posix().casefold() in seen for parent in PurePosixPath(entry.path).parents):
            raise ValueError(f"{entry.path}: receipt destination is beneath another listed file")
    return Receipt(baseline_head, tuple(sorted(ordered, key=lambda entry: entry.path)))


def write(pack_root: Path, baseline_head: str, entries: Iterable[Entry]) -> Receipt:
    """Install a complete receipt atomically and refuse to replace an existing one."""
    pack_root = Path(pack_root).resolve(strict=True)
    require_no_pending(pack_root)
    receipt = _validate(pack_root, baseline_head, entries)
    payload = {
        "schema_version": 1, "baseline_head": receipt.baseline_head,
        "entries": [asdict(entry) for entry in receipt.entries],
    }
    target = pack_root / PENDING_NAME
    with TemporaryDirectory(prefix="receipt-", dir=staging_dir(pack_root)) as temporary:
        candidate = Path(temporary) / PENDING_NAME
        with candidate.open("w", encoding="utf-8", newline="\n") as file:
            json.dump(payload, file, indent=2)
            file.write("\n")
            file.flush()
            os.fsync(file.fileno())
        try:
            os.link(candidate, target)
        except FileExistsError as error:
            raise ValueError(f"{target}: pending receipt already exists") from error
    return receipt


def read(pack_root: Path) -> Receipt:
    pack_root = Path(pack_root).resolve(strict=True)
    path = pack_root / PENDING_NAME
    if not stat.S_ISREG(path.lstat().st_mode):
        raise ValueError(f"{path}: expected a regular pending receipt")

    payload = json.loads(path.read_bytes())
    if (not isinstance(payload, dict) or payload.keys() != {"schema_version", "baseline_head", "entries"}
            or type(payload["schema_version"]) is not int or payload["schema_version"] != 1
            or not isinstance(payload["entries"], list)):
        raise ValueError(f"{path}: invalid schema-1 pending receipt")

    entries = []
    for row in payload["entries"]:
        if not isinstance(row, dict) or row.keys() != {"path", "before_sha256", "after_sha256"}:
            raise ValueError(f"{path}: invalid receipt entry")
        entries.append(Entry(**row))

    receipt = _validate(pack_root, payload["baseline_head"], entries)
    if tuple(entries) != receipt.entries:
        raise ValueError(f"{path}: receipt paths are out of order")
    return receipt


def clear(pack_root: Path) -> None:
    path = Path(pack_root) / PENDING_NAME
    if not stat.S_ISREG(path.lstat().st_mode):
        raise ValueError(f"{path}: expected a regular pending receipt")
    path.unlink()
