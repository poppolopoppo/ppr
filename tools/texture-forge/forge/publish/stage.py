"""Stage and install one validated set of pack-relative byte changes."""

import hashlib
import os
import stat
import subprocess
from collections.abc import Mapping
from contextlib import contextmanager
from dataclasses import dataclass
from pathlib import Path
from tempfile import TemporaryDirectory

from ..qa.report import require_approval
from . import receipt
from .receipt import Entry, Receipt


def _git(directory: Path, *args: str) -> bytes:
    result = subprocess.run(["git", "-C", str(directory), *args], capture_output=True, check=False)
    if result.returncode != 0:
        raise ValueError(f"{directory}: git {args[0]}: {os.fsdecode(result.stderr).strip()}")
    return result.stdout


@dataclass(frozen=True)
class _Baseline:
    repository: Path
    blobs: dict[str, tuple[str, str]]

    def content(self, path: str) -> bytes | None:
        record = self.blobs.get(path)
        if record is None:
            return None
        mode, oid = record
        if mode not in ("100644", "100755"):
            raise ValueError(f"{path}: Git baseline is not a regular file")
        return _git(self.repository, "cat-file", "blob", oid)


def _baseline(pack_root: Path, head: str) -> _Baseline:
    repository = Path(os.fsdecode(_git(pack_root, "rev-parse", "--show-toplevel").rstrip(b"\r\n"))).resolve()
    location = pack_root.relative_to(repository)
    prefix = "" if location == Path(".") else f"{location.as_posix()}/"
    pathspec = ("--", f":(literal){location.as_posix()}") if prefix else ()
    tree = _git(repository, "ls-tree", "-rz", "--full-tree", head, *pathspec)
    blobs = {}
    for row in tree.split(b"\0")[:-1]:
        header, name = row.split(b"\t", 1)
        mode, _, oid = header.decode("ascii").split()
        relative = os.fsdecode(name)
        if relative.startswith(prefix):
            blobs[relative.removeprefix(prefix)] = (mode, oid)
    return _Baseline(repository, blobs)


@contextmanager
def _locked(pack_root: Path):
    """Serialize Forge commands; the OS releases the lock on process exit."""
    directory = receipt.staging_dir(pack_root)
    lock = directory / ".lock"
    if lock.is_symlink() or (lock.exists() and not lock.is_file()):
        raise ValueError(f"{lock}: expected a regular lock file")

    # Keep the lock file inode between commands, even after a successful install.
    with lock.open("a+b") as file:
        try:
            if os.name == "nt":
                import msvcrt

                file.seek(0)
                msvcrt.locking(file.fileno(), msvcrt.LK_NBLCK, 1)
            else:
                import fcntl

                fcntl.flock(file, fcntl.LOCK_EX | fcntl.LOCK_NB)
        except OSError as error:
            raise ValueError(f"{lock}: cannot acquire the publication lock: {error}") from error
        yield directory


def _digest(content: bytes | None) -> str | None:
    return None if content is None else hashlib.sha256(content).hexdigest()


def _current(pack_root: Path, relative: str) -> str | None:
    path = receipt.destination(pack_root, relative)
    try:
        return _digest(path.read_bytes())
    except FileNotFoundError:
        return None


def _replace(directory: Path, target: Path, content: bytes) -> None:
    """Install bytes atomically without consuming a staged source."""
    with TemporaryDirectory(prefix="install-", dir=directory) as temporary:
        fresh = Path(temporary) / "content"
        with fresh.open("wb") as stream:
            stream.write(content)
            stream.flush()
            os.fsync(stream.fileno())
        os.replace(fresh, target)


def _blob_path(directory: Path, digest: str) -> Path:
    path = directory / f"{digest}.blob"
    try:
        if not stat.S_ISREG(path.lstat().st_mode):
            raise ValueError(f"{path}: expected a regular staged file")
    except FileNotFoundError:
        pass
    return path


def _stage(pack_root: Path, directory: Path, changes: Mapping[str, bytes | None]) -> Receipt:
    """Check touched destinations against HEAD and stage replacement bytes under the pack lock."""
    receipt.require_no_pending(pack_root)
    head = _git(pack_root, "rev-parse", "--verify", "HEAD^{commit}").decode("ascii").strip()
    baseline = _baseline(pack_root, head)

    entries = []
    for path, content in changes.items():
        current = _current(pack_root, path)
        if current != _digest(baseline.content(path)):
            raise ValueError(f"{path}: destination does not match its Git baseline")
        changed = _digest(content)
        if changed != current:
            entries.append(Entry(path, current, changed))
    transaction = receipt._validate(pack_root, head, entries)

    for entry in transaction.entries:
        if entry.after_sha256 is not None:
            blob = _blob_path(directory, entry.after_sha256)
            if not blob.exists() or _digest(blob.read_bytes()) != entry.after_sha256:
                _replace(directory, blob, changes[entry.path])
    return transaction


def _staged_bytes(directory: Path, entry: Entry) -> bytes:
    return _blob_path(directory, entry.after_sha256).read_bytes()


def _install_order(path: str, digest: str | None) -> tuple[int, str]:
    if path == "pack.toml":
        return 3, path
    if digest is None:
        return 2, path
    return (1 if path.endswith(".toml") else 0), path


def _prepare(pack_root: Path, directory: Path, transaction: Receipt, source, *, forward: bool, fresh: bool = False):
    actions = []
    for entry in transaction.entries:
        current = _current(pack_root, entry.path)
        expected = (entry.before_sha256,) if fresh else (entry.before_sha256, entry.after_sha256)
        if current not in expected:
            raise ValueError(f"{entry.path}: unrecognized destination bytes")
        target = entry.after_sha256 if forward else entry.before_sha256
        if current == target:
            continue

        path = pack_root / entry.path
        parent = next(parent for parent in path.parents if parent.exists())
        if parent.stat().st_dev != directory.stat().st_dev:
            raise ValueError(f"{entry.path}: destination is not on the staging volume")
        content = source(entry) if target is not None else None
        if _digest(content) != target:
            raise ValueError(f"{entry.path}: replacement hash does not match the receipt")
        actions.append((entry, current, target, content))
    return sorted(actions, key=lambda action: _install_order(action[0].path, action[2]))


def _finish(pack_root: Path, directory: Path, transaction: Receipt, actions, *, forward: bool) -> None:
    for entry, previous, _, content in actions:
        if _current(pack_root, entry.path) != previous:
            raise ValueError(f"{entry.path}: destination changed during publication")
        path = receipt.destination(pack_root, entry.path)
        if content is None:
            path.unlink()
        else:
            path.parent.mkdir(parents=True, exist_ok=True)
            _replace(directory, path, content)

    for entry in transaction.entries:
        target = entry.after_sha256 if forward else entry.before_sha256
        if _current(pack_root, entry.path) != target:
            raise ValueError(f"{entry.path}: installed hash does not match the receipt")

    receipt.clear(pack_root)
    for digest in {entry.after_sha256 for entry in transaction.entries} - {None}:
        _blob_path(directory, digest).unlink(missing_ok=True)


def _commit(pack_root: Path, directory: Path, transaction: Receipt) -> None:
    """Install staged sources only after validating them and writing the receipt."""
    receipt.require_no_pending(pack_root)
    transaction = receipt._validate(pack_root, transaction.baseline_head, transaction.entries)
    if not transaction.entries:
        return

    actions = _prepare(pack_root, directory, transaction, lambda entry: _staged_bytes(directory, entry),
                       forward=True, fresh=True)
    receipt.write(pack_root, transaction.baseline_head, transaction.entries)
    _finish(pack_root, directory, transaction, actions, forward=True)


def publish(pack_root: Path, changes: Mapping[str, bytes | None], qa_report: Path,
            *, exception: Path | None = None, generation_report: Path | None = None) -> None:
    """Admit, stage and install only the approved pack state."""
    pack_root = Path(pack_root).resolve(strict=True)
    receipt.require_no_pending(pack_root)
    require_approval(pack_root, changes, qa_report, exception=exception,
                     generation_report=generation_report)
    with _locked(pack_root) as directory:
        receipt.require_no_pending(pack_root)
        require_approval(pack_root, changes, qa_report, exception=exception,
                         generation_report=generation_report)
        _commit(pack_root, directory, _stage(pack_root, directory, changes))
