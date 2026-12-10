import json
import os
from pathlib import Path
from shutil import copytree

import pytest
from PIL import Image

from forge.cli import main
from forge.cook.dds import DXGI, parse


@pytest.fixture
def exported_maps(fixture_pack):
    root = fixture_pack.parent
    source = root / "export"
    textures = source / "textures"
    planes = source / "planes" / "stone"
    textures.mkdir(parents=True)
    planes.mkdir(parents=True)
    Image.new("RGB", (8, 8), (143, 125, 92)).save(textures / "stone.png")
    Image.new("RGB", (8, 8), (128, 128, 255)).save(textures / "stone_n.png")
    for channel, value in (("ao", 230), ("roughness", 90), ("height", 125)):
        Image.new("L", (8, 8), value).save(planes / f"{channel}.png")
    Image.new("RGB", (8, 8), (22, 53, 12)).save(planes / "emissive.png")
    options = ["--repo-root", str(root), "--pack-root", str(fixture_pack)]
    return root, source, options


def test_import_missing_map_leaves_no_run(exported_maps, capsys):
    root, source, options = exported_maps
    (source / "textures/stone_n.png").unlink()

    assert main(["import-maps", *options, "--input-dir", "export", "--output-dir", "imported",
                 "--material", "glow_rock"]) != 0
    assert "stone_n.png" in capsys.readouterr().err
    assert not (root / "imported").exists()


def test_import_cooks_work_from_snapshot(exported_maps):
    root, source, options = exported_maps
    assert main(["import-maps", *options, "--input-dir", "export", "--output-dir", "imported",
                 "--material", "glow_rock"]) == 0
    (source / "planes/stone/ao.png").unlink()

    assert main(["pack", *options, "--generated-dir", "imported", "--stem", "stone",
                 "--mask-stem", "stone"]) == 0
    with Image.open(root / "packed/textures/arh_stone.png") as image:
        assert image.getpixel((3, 4)) == (230, 90, 125, 53)

    encoder = os.environ.get("TEXTURE_FORGE_ENCODER")
    if not encoder or not Path(encoder).is_file():
        return

    assert main(["cook", *options, "--generated-dir", "imported", "--material", "glow_rock",
                 "--encoder", encoder]) == 0
    for stem, role in (("stone", "colour"), ("stone_n", "normal"), ("arh_stone", "surface")):
        info = parse((root / "cooked/textures" / f"{stem}.dds").read_bytes())
        assert info.dxgi == DXGI[role]
        assert info.levels == ((8, 8), (4, 4), (2, 2), (1, 1))


def test_registered_paths_keep_equal_basenames_distinct(exported_maps, fixture_pack):
    root, source, options = exported_maps
    for descriptor, previous, directory in (
        ("colour", "stone", "body"), ("normal", "stone_n", "detail"),
        ("surface", "arh_stone", "surface"),
    ):
        path = fixture_pack / "textures" / f"{descriptor}.toml"
        basename = "arh_stone" if descriptor == "surface" else "tile"
        path.write_text(path.read_text().replace(f"textures/{previous}.dds", f"textures/{directory}/{basename}.dds"))
        if descriptor != "surface":
            nested = source / "textures" / directory
            nested.mkdir()
            (source / "textures" / f"{previous}.png").rename(nested / "tile.png")

    assert main(["import-maps", *options, "--input-dir", "export", "--output-dir", "imported",
                 "--material", "glow_rock"]) == 0
    for directory, expected in (("body", (143, 125, 92)), ("detail", (128, 128, 255))):
        with Image.open(root / "imported" / "textures" / directory / "tile.png") as image:
            assert image.getpixel((0, 0)) == expected

    assert main(["pack", *options, "--generated-dir", "imported", "--stem", "stone"]) == 0
    assert (root / "packed/textures/surface/arh_stone.png").is_file()
    encoder = os.environ.get("TEXTURE_FORGE_ENCODER")
    if not encoder or not Path(encoder).is_file():
        return
    assert main(["cook", *options, "--generated-dir", "imported", "--material", "glow_rock",
                 "--encoder", encoder]) == 0
    for relative, role in (("body/tile", "colour"), ("detail/tile", "normal"), ("surface/arh_stone", "surface")):
        info = parse((root / "cooked/textures" / f"{relative}.dds").read_bytes())
        assert info.dxgi == DXGI[role]


def test_import_background_uses_its_registered_path(tmp_path, fixture_pack, capsys):
    source = tmp_path / "export/textures/backgrounds/background_gallery.png"
    source.parent.mkdir(parents=True)
    Image.new("RGB", (16, 16), (39, 43, 61)).save(source)
    descriptor = fixture_pack / "textures/background_gallery.toml"
    descriptor.write_text('schema_version = 1\nrole = "colour"\n'
                          'source = "textures/backgrounds/background_gallery.dds"\n')
    manifest = fixture_pack / "pack.toml"
    manifest.write_text(manifest.read_text() + '\n[assets.gallery]\nkind = "image.texture"\n'
                        'descriptor = "textures/background_gallery.toml"\n')
    common = ["--repo-root", str(tmp_path), "--pack-root", str(fixture_pack)]

    assert main(["import-maps", *common, "--input-dir", "export", "--output-dir", "imported",
                 "--background", "background_gallery"]) == 0, capsys.readouterr().err
    target = tmp_path / "imported" / source.relative_to(tmp_path / "export")
    assert target.read_bytes() == source.read_bytes()
    record = json.loads((tmp_path / "imported/generation.json").read_bytes())
    assert record["backgrounds"] == ["background_gallery"]
    assert set(record["files"]) == {"textures/backgrounds/background_gallery.png"}

    encoder = os.environ.get("TEXTURE_FORGE_ENCODER")
    measure = os.environ.get("TEXTURE_FORGE_MEASURE")
    if not encoder or not Path(encoder).is_file() or not measure or not Path(measure).is_file():
        return

    selection = ["--generated-dir", "imported", "--background", "background_gallery"]
    assert main(["cook", *common, *selection, "--encoder", encoder]) == 0
    cooked = tmp_path / "cooked/textures/backgrounds/background_gallery.dds"
    assert parse(cooked.read_bytes()).dxgi == DXGI["colour"]
    assert main(["validate", *common, *selection, "--measure", measure]) == 0
    result = json.loads(capsys.readouterr().out)
    assert result["inventory"] == {"expected": 1, "measured": 1}


@pytest.mark.parametrize("command,out_flag", [("generate", "--output-dir"), ("all", "--out")])
@pytest.mark.parametrize("selection", [[], ["--material", "material_magma_rock"]])
def test_legacy_generation_does_not_replace_material_maker_maps(command, out_flag, selection, tmp_path, capsys):
    repo = Path(__file__).resolve().parents[3]
    pack = repo / "assets/worldgen/default"
    args = [command, "--repo-root", str(tmp_path), "--pack-root", "pack", out_flag, "out",
            "--mode", "procedural", *selection]
    copytree(pack, tmp_path / "pack", ignore=lambda _, names: [name for name in names if name.endswith(".dds")])

    assert main(args) == 1
    assert "use forge import-maps" in capsys.readouterr().err
    assert not (tmp_path / "out").exists()


def test_legacy_generation_checks_version_two_registered_asset_keys(fixture_pack, capsys):
    root = fixture_pack.parent
    (fixture_pack / "material-maker.provenance.json").write_text(json.dumps({
        "schema_version": 2, "materials": {"stone": {}}, "material_assets": {"stone": "glow_rock"},
    }))
    assert main(["generate", "--repo-root", str(root), "--pack-root", str(fixture_pack),
                 "--output-dir", "out", "--material", "glow_rock", "--mode", "procedural"]) == 1
    assert "use forge import-maps" in capsys.readouterr().err
