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
from forge.cook import encode as cook_encoder
from forge.cook.encode import EncodeError, encode

MANGO_REVISION = "3c203ae44de9e6b1b84a876fd58ed3a00cc34dd4"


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


def _surface_fixture():
    pixels = np.full((4, 12, 4), 255, dtype=np.uint8)
    ramp = np.arange(16).reshape(4, 4, 1)
    pixels[:, :4, :3] = [1, 8, 1] + ramp * [7, 5, 3]
    pixels[:, 4:8, :3] = [1, 8, 1] + ramp * [2, 2, 2]
    pixels[:, 8:, :3] = [73, 129, 202]
    return pixels


def _mango_surface_levels(native_encoder, tmp_path, name, pixels, payload):
    encoder = Path(native_encoder)
    measure = encoder.with_name("texture_forge_mips_tests" + encoder.suffix)
    height, width = pixels.shape[:2]
    source, texture, dump = (tmp_path / f"{name}{suffix}" for suffix in (".rgba", ".dds", "-dump"))
    source.write_bytes(pixels.tobytes())
    texture.write_bytes(dds.header(dds.DXGI["surface"], width, height) + payload)
    subprocess.run([measure, "--measure", "--role", "arh", "--width", str(width), "--height", str(height),
                    "--source-rgba", source, "--dds", texture, "--dump-levels", dump],
                   capture_output=True, check=True)
    return [
        np.rint(np.fromfile(dump / f"decoded_{w}x{h}.rgba", dtype="<f4").reshape(h, w, 4) * 255).astype(int)
        for w, h in dds.chain_levels(width, height)
    ]


def _bc7_mode(block):
    return (block[0] & -block[0]).bit_length() - 1


def _mode6_endpoints(block):
    bits = int.from_bytes(block, "little")
    return np.array([
        [2 * ((bits >> (7 + 14 * channel + 7 * end)) & 127) + ((bits >> (63 + end)) & 1)
         for end in range(2)]
        for channel in range(4)
    ])


def test_neutral_surface_repairs_only_offending_mode6_blocks(native_encoder, tmp_path):
    pixels = _surface_fixture()
    # Colour and surface pass identical RGBA8 base pixels to the same BC7 encoder.
    raw_base = encode(pixels, role="colour")
    actual = encode(pixels, role="surface")
    assert encode(pixels, role="surface") == actual
    original_levels = _mango_surface_levels(native_encoder, tmp_path, "original", pixels, raw_base)
    repaired_levels = _mango_surface_levels(native_encoder, tmp_path, "repaired", pixels, actual)
    assert all((level[..., 3] == 255).all() for level in repaired_levels)

    worst = np.zeros(3, dtype=int)
    cases = set()
    repair_mask = 0xFFFF << 49
    for column in range(3):
        offset = column * 16
        before, after = (payload[offset:offset+16] for payload in (raw_base, actual))
        mode = _bc7_mode(before)
        old_pixels = original_levels[0][:, column*4:(column+1)*4]
        new_pixels = repaired_levels[0][:, column*4:(column+1)*4]
        offending = (old_pixels[..., 3] != 255).any()
        if offending:
            assert _bc7_mode(after) == mode == 6 and before != after
            assert not ((int.from_bytes(before, "little") ^ int.from_bytes(after, "little")) & ~repair_mask)
            endpoints = _mode6_endpoints(after)
            assert (endpoints[3] == 255).all()
            worst = np.maximum(worst, np.abs((endpoints - _mode6_endpoints(before))[:3]).max(axis=1))
            assert np.abs(old_pixels[..., :3] - new_pixels[..., :3]).max() <= 1
            cases.add("repaired mode 6")
        else:
            assert before == after
            cases.add("opaque mode 6" if mode == 6 else "non-mode-6")
    assert cases == {"repaired mode 6", "opaque mode 6", "non-mode-6"}
    assert worst.tolist() == [1, 1, 1]


def test_varying_surface_keeps_bc7_bytes_at_the_base(native_encoder, tmp_path):
    pixels = _surface_fixture()
    # One changed byte, in a different block, disables repair for the whole texture.
    pixels[-1, -1, 3] = 254
    expected = encode(pixels, role="colour")[:48]
    actual = encode(pixels, role="surface")
    assert actual[:48] == expected
    levels = _mango_surface_levels(native_encoder, tmp_path, "varying", pixels, actual)
    assert (levels[0][:, :4, 3] != 255).any()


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


@pytest.fixture
def cache_cook(monkeypatch, fixture_pack, cook_args):
    root = fixture_pack.parent
    binary = root / "test-encoder"
    binary.write_bytes(b"first executable")
    monkeypatch.setattr(cook_encoder, "_find_encoder", lambda _: str(binary))
    encoded_roles = []

    def run(command, content=b""):
        if command[1] == "--version":
            return b"test encoder revision 1\n"
        role, width, height = command[2], int(command[4]), int(command[6])
        encoded_roles.append(role)
        digest = hashlib.sha256(role.encode() + content).digest()
        size = dds.payload_length(width, height)
        return (digest * size)[:size]

    monkeypatch.setattr(cook_encoder, "_run", run)

    def invoke(name, *, cached=True):
        encoded_roles.clear()
        args = [*cook_args, "--output-dir", name]
        if cached:
            args += ["--cache-dir", "cache"]
        assert main(args) == 0
        output = root / name
        files = {path.name: path.read_bytes() for path in (output / "textures").iterdir()}
        return files, json.loads((output / "cook.json").read_bytes())

    return invoke, encoded_roles, binary


def test_cook_cache_cold_warm_and_disabled(fixture_pack, cache_cook):
    root = fixture_pack.parent
    invoke, encoded_roles, _ = cache_cook
    baseline, baseline_receipt = invoke("disabled", cached=False)
    assert len(encoded_roles) == 3
    assert not (root / "cache").exists()

    cold, cold_receipt = invoke("cold")
    assert len(encoded_roles) == 3
    assert (cold, cold_receipt) == (baseline, baseline_receipt)
    assert all(asset["cached"] is False for asset in cold_receipt["assets"].values())

    warm, warm_receipt = invoke("warm")
    assert not encoded_roles
    assert warm == cold
    for asset in cold_receipt["assets"].values():
        asset["cached"] = True
    assert warm_receipt == cold_receipt

    cache_files = {path.name: path.read_bytes() for path in (root / "cache").iterdir()}
    assert invoke("disabled-again", cached=False) == (baseline, baseline_receipt)
    assert len(encoded_roles) == 3
    assert {path.name: path.read_bytes() for path in (root / "cache").iterdir()} == cache_files


def test_cook_cache_reuses_other_assets_after_one_new_input(fixture_pack, cache_cook):
    root = fixture_pack.parent
    invoke, encoded_roles, _ = cache_cook
    before, old_receipt = invoke("cold")

    generated = root / "generated"
    relative = "textures/stone.png"
    Image.new("RGB", (4, 4), (12, 34, 56)).save(generated / relative)
    generation = generated / "generation.json"
    record = json.loads(generation.read_bytes())
    record["files"][relative] = hashlib.sha256((generated / relative).read_bytes()).hexdigest()
    generation.write_text(json.dumps(record), encoding="utf-8")
    assert main(["pack", "--repo-root", str(root), "--pack-root", str(fixture_pack),
                 "--generated-dir", "generated", "--output-dir", "packed-next"]) == 0
    (root / "packed").rename(root / "packed-old")
    (root / "packed-next").rename(root / "packed")

    after, receipt = invoke("changed")
    assert encoded_roles == ["color"]
    assert {name for name in before if before[name] != after[name]} == {"stone.dds"}
    assert receipt["generation_sha256"] == hashlib.sha256(generation.read_bytes()).hexdigest()
    assert receipt["generation_sha256"] != old_receipt["generation_sha256"]
    for entry in receipt["assets"].values():
        name = Path(entry["path"]).name
        assert entry["cached"] is (name != "stone.dds")
        assert entry["dds_sha256"] == hashlib.sha256(after[name]).hexdigest()


def test_cook_cache_changes_identity_when_executable_bytes_change(cache_cook):
    invoke, encoded_roles, binary = cache_cook
    expected, receipt = invoke("cold")
    binary.write_bytes(b"different executable, same revision")

    actual, new_receipt = invoke("new-encoder")
    assert actual == expected
    identity = hashlib.sha256(binary.read_bytes()).hexdigest()
    assert receipt["encoder_sha256"] != identity
    assert new_receipt == receipt | {"encoder_sha256": identity}
    assert len(encoded_roles) == 3


@pytest.mark.parametrize("damage", ["hash", "length"])
def test_cook_cache_repairs_corrupt_payload(fixture_pack, cache_cook, damage):
    invoke, encoded_roles, binary = cache_cook
    expected, receipt = invoke("cold")
    cache = fixture_pack.parent / "cache"
    index_path = cache / "index.json"
    index = json.loads(index_path.read_bytes())
    key, entry = next((key, entry) for key, entry in index.items() if entry["role"] == "normal")
    cached = cache / f"{key}.dds"
    original = expected["stone_n.dds"]
    assert entry == {
        "role": "normal",
        "input_sha256": next(a["input_sha256"] for a in receipt["assets"].values() if a["role"] == "normal"),
        "dds_sha256": hashlib.sha256(original).hexdigest(),
        "bytes": len(original),
        "encoder_digest": hashlib.sha256(binary.read_bytes()).hexdigest(),
    }
    if damage == "hash":
        cached.write_bytes(original[:-1] + bytes([original[-1] ^ 1]))
    else:
        truncated = original[:-1]
        cached.write_bytes(truncated)
        entry["bytes"] = len(truncated)
        entry["dds_sha256"] = hashlib.sha256(truncated).hexdigest()
        index_path.write_text(json.dumps(index), encoding="utf-8")

    actual, repaired = invoke("repair")
    assert encoded_roles == ["normal"]
    assert actual == expected
    assert cached.read_bytes() == original
    assert json.loads(index_path.read_bytes())[key]["dds_sha256"] == hashlib.sha256(original).hexdigest()
    assert all(a["cached"] is (a["role"] != "normal") for a in repaired["assets"].values())
    assert invoke("warm")[0] == expected
    assert not encoded_roles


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
