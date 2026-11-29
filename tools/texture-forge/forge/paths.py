"""Resolve Forge inputs and scratch paths within a PPR checkout."""

from dataclasses import dataclass
from pathlib import Path


@dataclass(frozen=True)
class ForgePaths:
    repo_root: Path
    pack_root: Path
    authoring_root: Path
    output_root: Path


def resolve(
    *,
    repo_root: str | Path | None = None,
    pack_root: str | Path | None = None,
    authoring_root: str | Path | None = None,
    output_root: str | Path | None = None,
) -> ForgePaths:
    """Use the source checkout by default; resolve all other roots against it."""
    root = Path(__file__).resolve().parents[3] if repo_root is None else Path(repo_root).resolve()

    def resolve_root(name: str, value: str | Path | None, default: str) -> Path:
        path = (root / (default if value is None else value)).resolve()
        if not path.is_relative_to(root):
            raise ValueError(f"{name} resolves outside repo_root {root}: {path}")
        return path

    return ForgePaths(
        repo_root=root,
        pack_root=resolve_root("pack_root", pack_root, "assets/worldgen/default"),
        authoring_root=resolve_root("authoring_root", authoring_root, "tools/texture-forge/authoring"),
        output_root=resolve_root("output_root", output_root, "tools/texture-forge/output"),
    )
