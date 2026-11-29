import hashlib
import json
import os
import shutil
import subprocess
from pathlib import Path

import numpy as np
import pytest
from PIL import Image

from forge.cli import main
from forge.cook import dds
from forge.cook.encode import EncodeError, encode

MANGO_REVISION = "0208414828e3fdb278d15b7c436125fdea8725ab"


@pytest.fixture
def native_encoder(monkeypatch):
    binary = os.environ.get("TEXTURE_FORGE_ENCODER") or shutil.which("texture_forge_encode")
    if not binary:
        pytest.skip("opt-in texture_forge_encode target is not on PATH or in TEXTURE_FORGE_ENCODER")
    binary = str(Path(binary).resolve())
    assert Path(binary).is_file()
    monkeypatch.setenv("TEXTURE_FORGE_ENCODER", binary)
    return binary


def _run(binary, *args, payload=b""):
    return subprocess.run([binary, *args], input=payload, capture_output=True, check=False)


def test_version_names_the_pinned_mango_and_forge_revision(native_encoder):
    result = _run(native_encoder, "--version")
    assert result.returncode == 0
    assert result.stderr == b""
    assert b"texture_forge_encode" in result.stdout
    assert b"Mango " + MANGO_REVISION.encode() in result.stdout
    assert b"revision " in result.stdout


def test_native_encoder_rejects_non_multiple_of_four(native_encoder):
    result = _run(native_encoder, "--role", "arh", "--width", "6", "--height", "4", payload=bytes(96))
    assert result.returncode != 0
    assert not result.stdout
    assert b"multiple" in result.stderr


@pytest.mark.parametrize("size", [63, 65])
def test_native_encoder_requires_exact_rgba_byte_count(native_encoder, size):
    result = _run(native_encoder, "--role", "color", "--width", "4", "--height", "4", payload=bytes(size))
    assert result.returncode != 0
    assert not result.stdout
    assert result.stderr


@pytest.mark.parametrize("role", ["colour", "normal", "surface"])
def test_native_payload_is_tight_and_repeatable(native_encoder, role):
    rgba = np.random.default_rng(21).integers(0, 256, size=(4, 12, 4), dtype=np.uint8)
    first = encode(rgba, role=role)
    second = encode(rgba, role=role)
    assert len(first) == dds.payload_length(12, 4)
    assert hashlib.sha256(first).digest() == hashlib.sha256(second).digest()


def test_flat_normal_has_exact_bc5_endpoints_through_the_tail(native_encoder):
    rgba = np.full((4, 12, 4), [128, 128, 255, 247], dtype=np.uint8)
    payload = encode(rgba, role="normal")
    expected_channel = bytes([128, 128]) + bytes(6)

    assert len(payload) == 112
    assert payload == (expected_channel * 2) * (len(payload) // 16)


@pytest.mark.parametrize(
    "status, stdout, error",
    [(1, bytes(48), "failed"), (0, bytes(47), "expected 48"), (0, bytes(49), "expected 48")],
)
def test_client_requires_both_zero_exit_and_exact_stdout(monkeypatch, status, stdout, error):
    monkeypatch.setenv("TEXTURE_FORGE_ENCODER", "test-encoder")
    monkeypatch.setattr(shutil, "which", lambda _: "/fake/test-encoder")
    monkeypatch.setattr(subprocess, "run", lambda *args, **kwargs:
                        subprocess.CompletedProcess(args[0], status, stdout, b"diagnostic"))

    with pytest.raises(EncodeError, match=error):
        encode(np.zeros((4, 4, 4), dtype=np.uint8), role="colour")


@pytest.fixture
def cook_args(fixture_pack):
    generated = fixture_pack.parent / "generated"
    sources = {
        "textures/stone.png": ("RGB", (80, 160, 240)),
        "textures/stone_n.png": ("RGB", (128, 128, 255)),
        "planes/stone/ao.png": ("L", 36),
        "planes/stone/roughness.png": ("L", 132),
        "planes/stone/height.png": ("L", 45),
        "planes/stone/emissive.png": ("RGB", (0, 0, 0)),
    }
    hashes = {}
    for relative, (mode, color) in sources.items():
        path = generated / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        Image.new(mode, (4, 4), color).save(path)
        hashes[relative] = hashlib.sha256(path.read_bytes()).hexdigest()
    (generated / "generation.json").write_text(json.dumps({
        "schema_version": 1, "pack_id": "forge.fixture", "files": hashes,
    }), encoding="utf-8")

    roots = ["--repo-root", str(fixture_pack.parent), "--pack-root", str(fixture_pack)]
    assert main(["pack", *roots, "--generated-dir", "generated"]) == 0
    return ["cook", *roots, "--generated-dir", "generated", "--packed-dir", "packed"]


def test_cook_publishes_role_correct_dds_candidates_in_scratch(native_encoder, fixture_pack, cook_args):
    before = {path: path.read_bytes() for path in fixture_pack.rglob("*") if path.is_file()}
    assert main(cook_args) == 0
    output = fixture_pack.parent / "cooked"

    for name, role in [("stone", "colour"), ("stone_n", "normal"), ("arh_stone", "surface")]:
        info = dds.parse((output / "textures" / f"{name}.dds").read_bytes())
        assert (info.dxgi, info.mip_count, info.payload_length) == (dds.DXGI[role], 3, 48)
    record = json.loads((output / "cook.json").read_bytes())
    assert MANGO_REVISION in record["encoder"]
    assert {path: path.read_bytes() for path in fixture_pack.rglob("*") if path.is_file()} == before


def test_missing_encoder_leaves_no_cooked_files(monkeypatch, capsys, fixture_pack, cook_args):
    monkeypatch.setenv("TEXTURE_FORGE_ENCODER", str(fixture_pack.parent / "absent-encoder"))
    assert main(cook_args) != 0
    assert "texture_forge_encode" in capsys.readouterr().err
    assert not (fixture_pack.parent / "cooked").exists()


def test_cook_refuses_packed_inputs_from_another_run(native_encoder, capsys, fixture_pack, cook_args):
    record = fixture_pack.parent / "generated/generation.json"
    record.write_bytes(record.read_bytes() + b"\n")

    assert main(cook_args) != 0
    assert "different generation run" in capsys.readouterr().err
    assert not (fixture_pack.parent / "cooked").exists()
