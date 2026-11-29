from pathlib import Path

import pytest

from forge.paths import ForgePaths, resolve


def test_relative_paths_are_resolved_against_repo_root(tmp_path, monkeypatch):
    monkeypatch.chdir(tmp_path)
    repo = tmp_path / "repo"

    assert resolve(repo_root="repo", pack_root="pack", output_root="scratch") == ForgePaths(
        repo_root=repo,
        pack_root=repo / "pack",
        authoring_root=repo / "tools/texture-forge/authoring",
        output_root=repo / "scratch",
    )


@pytest.mark.parametrize("field", ["pack_root", "authoring_root", "output_root"])
def test_paths_outside_repo_are_rejected(tmp_path, field):
    repo = tmp_path / "repo"
    repo.mkdir()

    for outside in ("../repo-other", tmp_path / "repo-other"):
        with pytest.raises(ValueError, match=field):
            resolve(repo_root=repo, **{field: outside})


def test_symlink_cannot_move_output_outside_repo(tmp_path):
    repo = tmp_path / "repo"
    repo.mkdir()
    outside = tmp_path / "outside"
    outside.mkdir()
    (repo / "scratch").symlink_to(outside, target_is_directory=True)

    with pytest.raises(ValueError, match="output_root"):
        resolve(repo_root=repo, output_root="scratch/run")


def test_defaults_are_anchored_to_the_checkout(tmp_path, monkeypatch):
    monkeypatch.chdir(tmp_path)
    repo = Path(__file__).resolve().parents[3]

    assert resolve() == ForgePaths(
        repo_root=repo,
        pack_root=repo / "assets/worldgen/default",
        authoring_root=repo / "tools/texture-forge/authoring",
        output_root=repo / "tools/texture-forge/output",
    )


def test_pack_and_authoring_roots_resolve_independently(tmp_path):
    pack = tmp_path / "packs" / "fixture"
    paths = resolve(repo_root=tmp_path, pack_root=pack, authoring_root="sources")

    assert paths.pack_root == pack
    assert paths.authoring_root == tmp_path / "sources"
    assert paths.output_root == tmp_path / "tools/texture-forge/output"
