import hashlib
import json
import os
from pathlib import Path

import pytest
from PIL import Image

from forge.cli import main


def _seal(root, path, content):
    target = root / path
    target.parent.mkdir(parents=True, exist_ok=True)
    target.write_bytes(content)
    return {"path": path, "sha256": hashlib.sha256(content).hexdigest()}


def _fixture(root, asset_key="material_stone"):
    archive = root / "archive"
    recipes = root / "recipes"
    recipes.mkdir()
    graph = _seal(archive, "graphs/1.ptex", b'{"seed_int":7}')
    original = _seal(archive, "raw/1.ptex", b'{"seed_int":0}')
    plane = root / "authored.png"
    Image.new("L", (64, 64), 201).save(plane)
    ao = _seal(archive, "maps/stone_ao.png", plane.read_bytes())
    recipe = {"source_id": 1, "seed": 7, "force_fallback": ["ao"]}
    source = {"schema_version": 1, "materials": {"stone": recipe}}
    recipe_bytes = json.dumps(source).encode()
    (recipes / "reference.json").write_bytes(recipe_bytes)
    (recipes / "release.json").write_text(json.dumps({
        "schema_version": 1, "size": 64, "spatial_emission": ["stone"],
    }))
    lock = {
        "schema_version": 1,
        "evidence": {"kb/community-map.json": hashlib.sha256(recipe_bytes).hexdigest()},
        "graphs": {"1": {"raw": original, "export": graph, "license": "CC-BY", "author": "Contributor"}},
        "materials": {"stone": {
            "asset_key": asset_key, "source": "1", "dependencies": ["1"], "seed": 7,
            "seed_applied": True, "fallback_channels": ["ao"], "maps": {"ao": ao},
        }},
    }
    lock_path = root / "sources.lock.json"
    lock_path.write_text(json.dumps(lock))
    out = root / "exports"
    args = ["export-material-maker", "--lock", str(lock_path), "--recipes", str(recipes),
            "--source-archive", str(archive), "--out", str(out), "--recipe", "stone"]
    return archive, out, args


def _render(_graphs, destination, _size):
    raw = destination / "1"
    raw.mkdir(parents=True)
    for role, mode, value in (
        ("albedo", "RGB", (192, 96, 32)),
        ("normal", "RGB", (128, 128, 255)),
        ("rough", "L", 128),
        ("displace", "L", 64),
        ("emission", "RGB", (10, 4, 63)),
    ):
        Image.new(mode, (64, 64), value).save(raw / f"1_{role}.png")
    return {"project_commit": "fixture", "tool_hashes": {"godot": "fixture"}}


def test_export_writes_normalized_maps_and_provenance(tmp_path, monkeypatch):
    from forge.material_maker import exporter

    _, out, args = _fixture(tmp_path)
    monkeypatch.setattr(exporter, "render_graphs", _render)
    assert main(args) == 0

    receipt = json.loads((out / "export.json").read_text())
    assert receipt["selection"] == ["stone"]
    assert receipt["graphs"]["1"]["license"] == "CC-BY"
    assert receipt["graphs"]["1"]["raw"]["sha256"] != receipt["graphs"]["1"]["export"]["sha256"]
    row = receipt["materials"]["stone"]
    assert row["seed"] == 7
    assert row["emission"] == "spatial"
    assert row["maps"]["albedo"]["origin"] == "graph"
    assert row["maps"]["ao"]["origin"] == "authored"
    for role, value in {"albedo": (192, 96, 32), "ao": 201, "height": 64, "emissive": (10, 4, 63)}.items():
        plane = row["maps"][role]
        path = out / plane["path"]
        assert plane["sha256"] == hashlib.sha256(path.read_bytes()).hexdigest()
        with Image.open(path) as image:
            assert image.getpixel((0, 0)) == value


def test_export_rejects_graph_drift_before_rendering(tmp_path, monkeypatch, capsys):
    from forge.material_maker import exporter

    archive, out, args = _fixture(tmp_path)
    monkeypatch.setattr(exporter, "render_graphs", lambda *_: pytest.fail("unsealed graph reached renderer"))
    (archive / "graphs" / "1.ptex").write_text('{"seed_int":9}')
    assert main(args) == 1
    assert "hash differs" in capsys.readouterr().err
    assert not out.exists()


def test_export_rejects_selection_outside_locked_recipes(tmp_path, capsys):
    _, out, args = _fixture(tmp_path)
    args[-1] = "unknown"
    assert main(args) == 1
    assert "unknown recipe" in capsys.readouterr().err
    assert not out.exists()


@pytest.fixture
def build_input(fixture_pack, monkeypatch):
    from forge.material_maker import exporter

    root = fixture_pack.parent
    _, exports, args = _fixture(root, asset_key="glow_rock")
    manifest = fixture_pack / "pack.toml"
    manifest.write_text(manifest.read_text().split("[assets.dark_rock]")[0])
    monkeypatch.setattr(exporter, "render_graphs", _render)
    assert main(args) == 0
    out = root / "build"
    options = ["build", "--repo-root", str(root), "--pack-root", str(fixture_pack),
               "--exports", str(exports), "--out", str(out)]
    return exports, out, options


@pytest.mark.parametrize("damage,diagnostic", [
    ("extra", "material inventory"), ("missing", "map inventory"), ("role", "color space"),
    ("extent", "dimensions"), ("bytes", "hash differs"), ("format", "PNG"),
    ("graph", "graph inventory"), ("license", "graph 1: missing author or license"),
    ("seed", "graph or seed identity differs"),
])
def test_build_rejects_invalid_export_before_import(build_input, capsys, damage, diagnostic):
    exports, out, options = build_input
    manifest = exports / "export.json"
    receipt = json.loads(manifest.read_bytes())
    maps = receipt["materials"]["stone"]["maps"]
    colour = maps["albedo"]
    if damage == "extra":
        receipt["materials"]["extra"] = receipt["materials"]["stone"]
    elif damage == "missing":
        del maps["height"]
    elif damage == "role":
        colour["color_space"] = "linear"
    elif damage == "extent":
        colour["size"] = [128, 128]
    elif damage == "bytes":
        (exports / colour["path"]).write_bytes(b"changed")
    elif damage == "format":
        path = exports / colour["path"]
        Image.new("RGB", (64, 64)).save(path, format="BMP")
        colour["sha256"] = hashlib.sha256(path.read_bytes()).hexdigest()
    elif damage == "graph":
        receipt["graphs"].clear()
    elif damage == "license":
        del receipt["graphs"]["1"]["license"]
    elif damage == "seed":
        receipt["materials"]["stone"]["seed"] += 1
    manifest.write_text(json.dumps(receipt))

    assert main(options) == 1
    assert diagnostic in capsys.readouterr().err
    assert not (out / "generated").exists()
    assert not (out / "qa.json").exists()


def test_full_build_qualifies_spatial_mask_without_installing(build_input, fixture_pack):
    exports, out, options = build_input
    for variable in ("TEXTURE_FORGE_ENCODER", "TEXTURE_FORGE_MEASURE"):
        if not Path(os.environ.get(variable, ".")).is_file():
            pytest.skip(f"native {variable} is unavailable")
    assert main(options) == 0
    with Image.open(out / "packed/textures/arh_stone.png") as arh:
        assert arh.getpixel((0, 0)) == (201, 127, 64, 63)
    qa = json.loads((out / "qa.json").read_bytes())
    assert qa["material_maker"]["scope"] == "complete-export"
    assert qa["material_maker"]["export_sha256"] == hashlib.sha256((exports / "export.json").read_bytes()).hexdigest()
    assert qa["inventory"]["measured"] == 3
    assert not (fixture_pack / "textures/stone.dds").exists()

    candidate = out / "candidate"
    provenance = candidate / "material-maker.provenance.json"
    installed = json.loads(provenance.read_bytes())
    assert installed["material_assets"] == {"stone": "glow_rock"}
    assert installed["export_sha256"] == qa["material_maker"]["export_sha256"]
    for role, name in (("colour", "stone"), ("normal", "stone_n"), ("surface", "arh_stone")):
        row = installed["materials"]["stone"][role]
        assert row["path"] == f"textures/{name}.dds"
        assert row["sha256"] == hashlib.sha256((candidate / row["path"]).read_bytes()).hexdigest()
        assert row["decision"] == "adapted"
    assert qa["publication"]["changes"][provenance.name] == hashlib.sha256(provenance.read_bytes()).hexdigest()


@pytest.mark.parametrize("partial", [False, True])
def test_targeted_build_cannot_issue_publication_approval(build_input, partial):
    exports, out, options = build_input
    for variable in ("TEXTURE_FORGE_ENCODER", "TEXTURE_FORGE_MEASURE"):
        if not Path(os.environ.get(variable, ".")).is_file():
            pytest.skip(f"native {variable} is unavailable")
    manifest = exports / "export.json"
    receipt = json.loads(manifest.read_bytes())
    if partial:
        receipt["inventory"].append("future_material")
        receipt["complete"] = False
        manifest.write_text(json.dumps(receipt))
        assert main(options) == 1
    assert main([*options, "--material", "stone"]) == 0
    evidence = json.loads((out / "validation.json").read_bytes())
    assert evidence["material_maker"]["scope"] == "targeted"
    assert not (out / "qa.json").exists()
    assert not (out / "candidate").exists()
