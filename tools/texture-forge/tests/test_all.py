"""`forge all` discovery, download control and end-to-end equivalence."""

import argparse
import json
import os
import sys
from pathlib import Path

import pytest

from forge import cli
from forge.cli import main
from forge.diffusion.models import MODEL_PROFILES


# ------------------------------------------------------------------
# discovery
# ------------------------------------------------------------------
def _build_binary(root: Path, preset: str, name: str, mtime: int) -> Path:
    path = root / "out/build" / preset / "tools/texture-forge/encode" / name
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_bytes(b"binary")
    os.utime(path, (mtime, mtime))
    return path


def test_encoder_resolution_prefers_explicit_then_env_then_newest(tmp_path, monkeypatch):
    monkeypatch.delenv("TEXTURE_FORGE_ENCODER", raising=False)
    old = _build_binary(tmp_path, "old", "texture_forge_encode", 100)
    new = _build_binary(tmp_path, "new", "texture_forge_encode", 200)

    assert cli._resolve_tool(tmp_path, None, "TEXTURE_FORGE_ENCODER", "texture_forge_encode") == new.resolve()

    monkeypatch.setenv("TEXTURE_FORGE_ENCODER", str(old))
    assert cli._resolve_tool(tmp_path, None, "TEXTURE_FORGE_ENCODER", "texture_forge_encode") == old.resolve()

    explicit = tmp_path / "explicit-encoder"
    explicit.write_bytes(b"binary")
    assert cli._resolve_tool(tmp_path, explicit, "TEXTURE_FORGE_ENCODER", "texture_forge_encode") == explicit.resolve()


def test_missing_tool_names_the_build_command(tmp_path, monkeypatch):
    monkeypatch.delenv("TEXTURE_FORGE_MEASURE", raising=False)
    with pytest.raises(RuntimeError) as caught:
        cli._resolve_tool(tmp_path, None, "TEXTURE_FORGE_MEASURE", "texture_forge_mips_tests")
    message = str(caught.value)
    assert "texture_forge_mips_tests not found" in message
    assert "cmake --preset clang-dev -B out/build/texture-forge" in message
    assert "--target texture_forge_mips_tests" in message


def test_model_dir_resolution_order(tmp_path, monkeypatch):
    from dataclasses import replace

    monkeypatch.delenv("PPR_SDXL_TURBO", raising=False)
    profile = replace(MODEL_PROFILES["turbo"], shared_dir=str(tmp_path / "shared"))
    monkeypatch.setitem(cli.MODEL_PROFILES, "turbo", profile)
    local = tmp_path / profile.local_dir

    assert cli._resolve_model_dir(tmp_path, None, profile) == local   # no checkpoint anywhere yet

    shared = Path(profile.shared_dir)
    shared.mkdir(parents=True)
    (shared / "model_index.json").write_text("{}")
    assert cli._resolve_model_dir(tmp_path, None, profile) == shared

    local.mkdir(parents=True)
    (local / "model_index.json").write_text("{}")
    assert cli._resolve_model_dir(tmp_path, None, profile) == local

    monkeypatch.setenv(profile.env_var, str(tmp_path / "env-model"))
    assert cli._resolve_model_dir(tmp_path, None, profile) == (tmp_path / "env-model").resolve()

    explicit = tmp_path / "explicit-model"
    assert cli._resolve_model_dir(tmp_path, explicit, profile) == explicit.resolve()


def test_missing_model_hints_at_download(tmp_path, monkeypatch):
    from dataclasses import replace

    monkeypatch.setattr(cli, "_torch_available", lambda: True)
    monkeypatch.delenv("PPR_SDXL_TURBO", raising=False)
    monkeypatch.setitem(cli.MODEL_PROFILES, "turbo",
                        replace(MODEL_PROFILES["turbo"], shared_dir=str(tmp_path / "shared")))
    args = argparse.Namespace(
        repo_root=tmp_path, pack_root=None, out=tmp_path / "run", material=[], seed=11,
        mode="diffusion", download=False, encoder=None, measure=None, model_dir=None,
        cache_dir=None, background_feather=False, model_profile="turbo", save_raw=None)

    with pytest.raises(RuntimeError, match="run with --download"):
        cli._all(args, ["all"])


def test_pack_root_defaults_to_the_shipped_pack(tmp_path):
    assert cli._resolve_pack_root(tmp_path, None) == tmp_path / "assets/worldgen/default"
    explicit = tmp_path / "pack"
    assert cli._resolve_pack_root(tmp_path, explicit) == explicit.resolve()


# ------------------------------------------------------------------
# --download
# ------------------------------------------------------------------
def _fake_hub(monkeypatch, calls, files=None):
    import types

    def snapshot_download(**kwargs):
        calls.append(kwargs)
        if files is None:
            raise SystemExit("stop after recording")
        for relative, content in files.items():
            target = Path(kwargs["local_dir"]) / relative
            target.parent.mkdir(parents=True, exist_ok=True)
            target.write_bytes(content)

    module = types.ModuleType("huggingface_hub")
    module.snapshot_download = snapshot_download
    monkeypatch.setitem(sys.modules, "huggingface_hub", module)


def test_download_requests_the_pinned_snapshot(tmp_path, monkeypatch):
    calls = []
    _fake_hub(monkeypatch, calls)
    model = tmp_path / "model"

    with pytest.raises(SystemExit):
        cli._download_model(model)

    (call,) = calls
    assert call["repo_id"] == "stabilityai/sdxl-turbo"
    assert call["revision"] == MODEL_PROFILES["turbo"].revision
    assert len(MODEL_PROFILES["turbo"].revision) == 40
    assert call["local_dir"] == str(model)
    patterns = call["allow_patterns"]
    assert "**/*.fp16.safetensors" in patterns
    assert "scheduler/*" in patterns
    assert "tokenizer/*" in patterns


def test_download_reports_a_hash_mismatch(tmp_path, monkeypatch):
    from forge.diffusion.models import _WEIGHT_HASHES

    files = {"model_index.json": b"{}"}
    files.update({relative: b"not the pinned weights" for relative in _WEIGHT_HASHES})
    calls = []
    _fake_hub(monkeypatch, calls, files)

    with pytest.raises(RuntimeError, match="does not reproduce the pinned"):
        cli._download_model(tmp_path / "model")


# ------------------------------------------------------------------
# interpreter re-exec
# ------------------------------------------------------------------
def test_missing_torch_reexecs_under_ppr_forge_python(tmp_path, monkeypatch):
    monkeypatch.setattr(cli, "_torch_available", lambda: False)
    stub = tmp_path / "python-with-torch"
    stub.write_bytes(b"stub")
    monkeypatch.setenv("PPR_FORGE_PYTHON", str(stub))
    executed = []

    def fake_execv(path, arguments):
        executed.append((path, arguments))
        raise SystemExit("re-exec")

    monkeypatch.setattr(cli.os, "execv", fake_execv)
    with pytest.raises(SystemExit):
        cli._ensure_torch(["all", "--out", "run"])

    assert executed == [(str(stub), [str(stub), "-m", "forge.cli", "all", "--out", "run"])]


def test_missing_torch_fails_with_the_bootstrap_line(monkeypatch):
    monkeypatch.setattr(cli, "_torch_available", lambda: False)
    monkeypatch.setenv("PPR_FORGE_PYTHON", sys.executable)

    with pytest.raises(RuntimeError) as caught:
        cli._ensure_torch(["all"])
    message = str(caught.value)
    assert "python3 -m venv tools/texture-forge/.venv" in message
    assert "pip install -e 'tools/texture-forge[dev,diffusion]'" in message


# ------------------------------------------------------------------
# end-to-end equivalence
# ------------------------------------------------------------------
ENCODER_STUB = """#!/usr/bin/env python3
import sys
if "--version" in sys.argv:
    print("stub-encoder-1")
    raise SystemExit(0)
width = int(sys.argv[sys.argv.index("--width") + 1])
height = int(sys.argv[sys.argv.index("--height") + 1])
sys.stdin.buffer.read()
total = 0
while True:
    total += ((width + 3) // 4 * 16) * ((height + 3) // 4)
    if width == 1 and height == 1:
        break
    width, height = max(1, width // 2), max(1, height // 2)
sys.stdout.buffer.write(bytes(total))
"""

MEASURE_STUB = """#!/usr/bin/env python3
import json
import sys
role = sys.argv[sys.argv.index("--role") + 1]
width = int(sys.argv[sys.argv.index("--width") + 1])
height = int(sys.argv[sys.argv.index("--height") + 1])
levels = []
while True:
    level = {"width": width, "height": height, "bilinear_edge_p99": 0.0,
             "trilinear_edge_p99": 0.0, "metrics_version": 2,
             "qualification": {"seam_excess": []}}
    if role == "normal":
        level.update(mean_error=[0.0, 0.0, 0.0], angular_rms=0.0, angular_p99=0.0,
                     flat_exact=True, alpha_coverage=None)
    else:
        level.update(mean_error=[0.0, 0.0, 0.0, 0.0],
                     alpha_coverage={"reference": 1, "decoded": 1})
        if role == "arh":
            level.update(roughness_p99=0.0, tail_green_error=0.0)
    levels.append(level)
    if width == 1 and height == 1:
        break
    width, height = max(1, width // 2), max(1, height // 2)
print(json.dumps(levels))
"""


def _stub(path: Path, source: str) -> Path:
    path.write_text(source, encoding="utf-8")
    path.chmod(0o755)
    return path


def _tree(root: Path) -> dict[str, bytes]:
    return {path.relative_to(root).as_posix(): path.read_bytes()
            for path in sorted(root.rglob("*")) if path.is_file()}


@pytest.mark.parametrize("stem", ["stone", "crystal"])
def test_all_material_run_matches_separate_verbs(fixture_pack, tmp_path, stem):
    from PIL import Image

    repo = fixture_pack.parent
    stubs = tmp_path / "stubs"
    stubs.mkdir()
    encoder = _stub(stubs / "encode", ENCODER_STUB)
    measure = _stub(stubs / "measure", MEASURE_STUB)
    common = ["--repo-root", str(repo), "--pack-root", str(fixture_pack)]
    if stem == "crystal":
        for path in fixture_pack.rglob("*.toml"):
            path.write_text(path.read_text().replace("stone", stem))

    run = tmp_path / "run"
    assert main(["all", *common, "--out", str(run), "--material", "glow_rock",
                 "--mode", "procedural", "--encoder", str(encoder),
                 "--measure", str(measure)]) == 0

    separate = tmp_path / "separate"
    assert main(["generate", *common, "--output-dir", str(separate / "generated"),
                 "--material", "glow_rock", "--mode", "procedural"]) == 0
    assert main(["pack", *common, "--generated-dir", str(separate / "generated"),
                 "--output-dir", str(separate / "packed"), "--stem", stem]) == 0
    assert main(["cook", *common, "--generated-dir", str(separate / "generated"),
                 "--packed-dir", str(separate / "packed"), "--output-dir", str(separate / "cooked"),
                 "--encoder", str(encoder)]) == 0
    assert main(["validate", *common, "--generated-dir", str(separate / "generated"),
                 "--packed-dir", str(separate / "packed"), "--cooked-dir", str(separate / "cooked"),
                 "--material", "glow_rock", "--measure", str(measure)]) == 0

    assert _tree(run) == _tree(separate)
    assert sorted(p.relative_to(run).as_posix() for p in run.rglob("*.dds")) == [
        f"cooked/textures/arh_{stem}.dds", f"cooked/textures/{stem}.dds", f"cooked/textures/{stem}_n.dds"]
    with Image.open(run / "packed" / "textures" / f"arh_{stem}.png") as packed_surface:
        alpha_min, alpha_max = packed_surface.getchannel("A").getextrema()
    if stem == "crystal":
        assert alpha_min == 0 < alpha_max
    else:
        assert (alpha_min, alpha_max) == (255, 255)


def test_stage_failure_names_the_stage(fixture_pack, tmp_path, capsys):
    stubs = tmp_path / "stubs"
    stubs.mkdir()
    encoder = _stub(stubs / "encode", ENCODER_STUB)
    measure = _stub(stubs / "measure", MEASURE_STUB)
    status = main(["all", "--repo-root", str(fixture_pack.parent), "--pack-root", str(fixture_pack),
                   "--out", str(tmp_path / "run"), "--material", "missing", "--mode", "procedural",
                   "--encoder", str(encoder), "--measure", str(measure)])

    assert status == 1
    assert "generate: unknown material 'missing'" in capsys.readouterr().err


def test_published_validation_reuses_only_matching_measurements(fixture_pack, tmp_path, capsys):
    encoder = _stub(tmp_path / "encode", ENCODER_STUB)
    measure = _stub(tmp_path / "measure", MEASURE_STUB)
    common = ["--repo-root", str(fixture_pack.parent), "--pack-root", str(fixture_pack)]
    args = ["--measure", str(measure)]
    assert main(["all", *common, *args, "--out", "run", "--mode", "procedural",
                 "--encoder", str(encoder)]) == 0
    capsys.readouterr()

    args = ["validate", *common, *args, "--generated-dir", "run/generated",
            "--packed-dir", "run/packed", "--cooked-dir", "run/cooked"]
    assert main(args) == 0
    scratch = json.loads(capsys.readouterr().out)
    prior = tmp_path / "prior.json"
    prior.write_text(json.dumps(scratch))

    for source in (fixture_pack.parent / "run/cooked/textures").glob("*.dds"):
        (fixture_pack / "textures" / source.name).write_bytes(source.read_bytes())

    published = [*args, "--published", "--reuse-qa", str(prior)]
    assert main(published) == 0
    installed = json.loads(capsys.readouterr().out)
    assert installed["reused_measurements"] == 3
    assert installed["assets"] == scratch["assets"]

    material = fixture_pack / "materials/glow_rock.toml"
    material.write_text(material.read_text() + "\nroughness = 0.31\n")
    assert main(published) == 0
    assert json.loads(capsys.readouterr().out)["reused_measurements"] == 2

    texture = fixture_pack / "textures/stone.dds"
    clean = texture.read_bytes()
    texture.write_bytes(clean[:-1] + bytes([clean[-1] ^ 1]))
    assert main(published) == 1
    broken = json.loads(capsys.readouterr().out)
    assert broken["violations"] == ["dds"]
    assert broken["reused_measurements"] == 1

    texture.write_bytes(clean)
    measure.write_text(MEASURE_STUB + "\n# Different measurer bytes.\n")
    assert main(published) == 0
    assert json.loads(capsys.readouterr().out)["reused_measurements"] == 0


def test_tool_env_var_accepts_a_command_on_path(tmp_path, monkeypatch):
    bindir = tmp_path / "bin"
    bindir.mkdir()
    stub = _stub(bindir / "my-encoder", "")
    monkeypatch.setenv("PATH", str(bindir) + os.pathsep + os.environ.get("PATH", ""))
    monkeypatch.setenv("TEXTURE_FORGE_ENCODER", "my-encoder")

    assert cli._resolve_tool(tmp_path, None, "TEXTURE_FORGE_ENCODER", "texture_forge_encode") == stub.resolve()
