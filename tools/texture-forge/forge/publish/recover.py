"""Recover explicitly from an interrupted publication."""

from pathlib import Path

from . import receipt
from .stage import _baseline, _digest, _finish, _locked, _prepare, _staged_bytes


def resume(pack_root: Path) -> None:
    pack_root = Path(pack_root).resolve(strict=True)
    with _locked(pack_root) as directory:
        transaction = receipt.read(pack_root)
        actions = _prepare(pack_root, directory, transaction, lambda entry: _staged_bytes(directory, entry),
                           forward=True)
        _finish(pack_root, directory, transaction, actions, forward=True)


def rollback(pack_root: Path) -> None:
    pack_root = Path(pack_root).resolve(strict=True)
    with _locked(pack_root) as directory:
        transaction = receipt.read(pack_root)
        baseline = _baseline(pack_root, transaction.baseline_head)
        originals = {}
        for entry in transaction.entries:
            content = baseline.content(entry.path)
            if _digest(content) != entry.before_sha256:
                raise ValueError(f"{entry.path}: before hash does not match the recorded Git baseline")
            originals[entry.path] = content

        actions = _prepare(pack_root, directory, transaction, lambda entry: originals[entry.path], forward=False)
        _finish(pack_root, directory, transaction, actions, forward=False)
