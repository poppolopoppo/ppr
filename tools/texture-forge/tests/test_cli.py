import json
import shutil
from pathlib import Path

import numpy as np
import pytest
from PIL import Image

from forge.cli import main


def _add_background_fixture(pack: Path) -> str:
    stem = "background_frontier_distant"
    repo = pack.parent
    (pack / "textures" / f"{stem}.toml").write_text(
        f'schema_version = 1\nsource = "textures/{stem}.dds"\nrole = "colour"\n', encoding="utf-8")
    with (pack / "pack.toml").open("a", encoding="utf-8") as manifest:
        manifest.write(f'\n[assets.{stem}]\nkind = "image.texture"\ndescriptor = "textures/{stem}.toml"\n')
    structure = repo / "tools/texture-forge/authoring/structure"
    (structure / "backgrounds").mkdir(parents=True, exist_ok=True)
    Image.fromarray(np.full((512, 512), 255, np.uint8), "L").save(
        structure / "backgrounds" / f"{stem}_alpha.png")
    (structure / "calibration.toml").write_text(
        f"[background_luminance]\n{stem} = [0.600, 0.610, 0.620, 0.630, 0.640, 0.650, 0.660]\n",
        encoding="utf-8")
    return stem


def test_generate_selects_only_the_requested_background(fixture_pack):
    stem = _add_background_fixture(fixture_pack)
    output = fixture_pack.parent / "generated"

    assert main([*_generate_args(fixture_pack), "--background", stem, "--output-dir", str(output)]) == 0
    assert {path.name for path in (output / "textures").glob("*.png")} == {f"{stem}.png"}


def test_bindings_scopes_the_inventory_to_the_background(fixture_pack):
    from forge.catalogue import Catalogue
    from forge.paths import resolve
    from forge.qa import report

    stem = _add_background_fixture(fixture_pack)
    paths = resolve(repo_root=fixture_pack.parent, pack_root=fixture_pack)
    catalogue = Catalogue.load(paths)

    keys, _ = report._bindings(catalogue, (), (stem,))

    assert keys == {stem}


def test_background_binding_rejects_duplicate_basenames(fixture_pack):
    from forge.catalogue import Catalogue, background_binding
    from forge.paths import resolve

    stem = _add_background_fixture(fixture_pack)
    (fixture_pack / "textures" / "duplicate.toml").write_text(
        f'schema_version = 1\nsource = "textures/{stem}.dds"\nrole = "colour"\n', encoding="utf-8")
    with (fixture_pack / "pack.toml").open("a", encoding="utf-8") as manifest:
        manifest.write(f'\n[assets.duplicate_{stem}]\nkind = "image.texture"\ndescriptor = "textures/duplicate.toml"\n')
    catalogue = Catalogue.load(resolve(repo_root=fixture_pack.parent, pack_root=fixture_pack))

    with pytest.raises(ValueError, match="ambiguous"):
        background_binding(catalogue, stem)


def test_generate_rejects_material_and_background_together(fixture_pack, capsys):
    stem = _add_background_fixture(fixture_pack)
    output = fixture_pack.parent / "generated"

    assert main([*_generate_args(fixture_pack), "--material", "glow_rock", "--background", stem,
                 "--output-dir", str(output)]) != 0
    assert "mutually exclusive" in capsys.readouterr().err


def _generate_args(pack: Path) -> list[str]:
    return ["generate", "--repo-root", str(pack.parent), "--pack-root", str(pack), "--mode", "procedural"]


def test_unknown_verb_reports_an_error(capsys):
    assert main(["paint"]) != 0
    assert "paint" in capsys.readouterr().err


def test_unknown_material_reports_an_error_without_creating_output(fixture_pack, capsys):
    output = fixture_pack.parent / "generated"

    assert main([*_generate_args(fixture_pack), "--material", "missing", "--output-dir", str(output)]) != 0
    assert "unknown material" in capsys.readouterr().err
    assert not output.exists()


def test_generate_requires_an_output_dir(fixture_pack, capsys):
    assert main(_generate_args(fixture_pack)) != 0
    assert "--output-dir" in capsys.readouterr().err


def test_selected_material_only_writes_scratch(fixture_pack):
    files_before = {path: path.read_bytes() for path in fixture_pack.rglob("*.toml")}
    output = fixture_pack.parent / "generated"

    assert main([*_generate_args(fixture_pack), "--material", "glow_rock", "--output-dir", str(output)]) == 0
    assert {path.relative_to(output).as_posix() for path in output.rglob("*") if path.is_file()} == {
        "textures/stone.png", "textures/stone_n.png",
        "planes/stone/ao.png", "planes/stone/roughness.png", "planes/stone/height.png", "planes/stone/emissive.png",
        "generation.json", "report.json",
    }
    assert {path: path.read_bytes() for path in fixture_pack.rglob("*") if path.is_file()} == files_before
    with Image.open(output / "textures/stone.png") as albedo:
        assert albedo.mode == "RGB"
        assert albedo.size == (256, 256)
        assert albedo.info["srgb"] == 0
    record = json.loads((output / "generation.json").read_text())
    assert record["mode"] == "procedural"
    assert record["materials"] == ["glow_rock"]


def test_unselected_run_includes_registered_lab_textures(fixture_pack):
    paths = fixture_pack / "textures"
    lab = {
        "lab_white": "colour",
        "lab_flat_normal": "normal",
    }
    with (fixture_pack / "pack.toml").open("a", encoding="utf-8") as manifest:
        for stem, role in lab.items():
            (paths / f"{stem}.toml").write_text(
                f'schema_version = 1\nsource = "textures/{stem}.dds"\nrole = "{role}"\n', encoding="utf-8",
            )
            manifest.write(f'\n[assets.{stem}]\nkind = "image.texture"\ndescriptor = "textures/{stem}.toml"\n')
    output = fixture_pack.parent / "generated"

    assert main([*_generate_args(fixture_pack), "--output-dir", str(output)]) == 0
    with Image.open(output / "textures/lab_white.png") as white, Image.open(
        output / "textures/lab_flat_normal.png",
    ) as normal:
        assert white.size == normal.size == (4, 4)
        assert white.getpixel((0, 0)) == (255, 255, 255)
        assert white.info["srgb"] == 0
        assert normal.getpixel((0, 0)) == (128, 128, 255)
        assert normal.info["gamma"] == 1.0


def test_colour_and_normal_without_surface_do_not_write_surface_planes(fixture_pack):
    manifest = fixture_pack / "pack.toml"
    text = manifest.read_text().replace(
        '[assets.arh_stone]\nkind = "image.texture"\ndescriptor = "textures/surface.toml"\n\n', "")
    manifest.write_text(text)
    for path in (fixture_pack / "materials").glob("*.toml"):
        path.write_text(path.read_text().replace('surface_texture = "arh_stone"\n', ""))
    out = fixture_pack.parent / "generated"

    assert main([*_generate_args(fixture_pack), "--output-dir", str(out)]) == 0
    record = json.loads((out / "generation.json").read_bytes())
    assert set(record["files"]) == {"textures/stone.png", "textures/stone_n.png"}
    assert not (out / "planes").exists()


def test_generate_refuses_output_through_a_symlink_into_the_pack(fixture_pack, capsys):
    linked = fixture_pack.parent / "linked"
    linked.symlink_to(fixture_pack, target_is_directory=True)

    assert main([*_generate_args(fixture_pack), "--output-dir", str(linked / "generated")]) != 0
    assert "output-dir" in capsys.readouterr().err
    assert not (fixture_pack / "generated").exists()


def test_repeated_materials_share_one_set_of_pngs(fixture_pack):
    output = fixture_pack.parent / "generated"
    args = [*_generate_args(fixture_pack), "--material", "dark_rock", "--material", "glow_rock",
            "--output-dir", str(output)]

    assert main(args) == 0
    record = json.loads((output / "generation.json").read_text())
    assert record["materials"] == ["dark_rock", "glow_rock"]
    assert sorted(record["files"]) == [
        "planes/stone/ao.png", "planes/stone/emissive.png", "planes/stone/height.png",
        "planes/stone/roughness.png", "textures/stone.png", "textures/stone_n.png",
    ]


def test_glass_alias_uses_the_same_recipe_as_full_catalogue(fixture_pack):
    repo = fixture_pack.parent
    scripts = repo / "scripts"
    scripts.mkdir()
    original = Path(__file__).resolve().parents[3] / "scripts/Generate-WorldgenAssets.py"
    shutil.copyfile(original, scripts / original.name)
    for path in (fixture_pack / "textures").glob("*.toml"):
        path.write_text(path.read_text().replace("stone", "glass"))
    manifest_path = fixture_pack / "pack.toml"
    manifest_path.write_text(manifest_path.read_text().replace("arh_stone", "arh_glass"))
    for path in (fixture_pack / "materials").glob("*.toml"):
        path.write_text(path.read_text().replace("arh_stone", "arh_glass"))

    with manifest_path.open("a") as manifest:
        for ident, tint, roughness in (("material_glass", "90AEDEFF", 0.28), ("lab_glass", "303838FF", 0.65)):
            entry = f'\n[assets.{ident}]\nkind = "sim.material"\ndescriptor = "materials/{ident}.toml"\n'
            manifest.write(entry)
            (fixture_pack / "materials" / f"{ident}.toml").write_text(
                'representation = "tile"\n[appearance]\nalbedo_texture = "rock_albedo"\n'
                'surface_texture = "arh_glass"\n'
                f'normal_texture = "rock_normal"\ncolor_rgba = "{tint}"\nroughness = {roughness}\n'
            )

    full, targeted = repo / "full", repo / "targeted"
    assert main([*_generate_args(fixture_pack), "--output-dir", str(full)]) == 0
    assert main([*_generate_args(fixture_pack), "--material", "lab_glass", "--output-dir", str(targeted)]) == 0
    expected = json.loads((full / "generation.json").read_bytes())["files"]
    actual = json.loads((targeted / "generation.json").read_bytes())["files"]
    assert len(actual) == 6 and actual == expected


def test_generation_identity_binds_the_authored_material_descriptor(fixture_pack):
    def generate(directory, *selection):
        output = fixture_pack.parent / directory
        assert main([*_generate_args(fixture_pack), "--output-dir", str(output), *selection]) == 0
        return json.loads((output / "generation.json").read_bytes())

    full = generate("full")
    targeted = generate("targeted", "--material", "dark_rock")
    assert full["recipe_sha256"] == targeted["recipe_sha256"]
    assert full["files"]["textures/stone.png"] == targeted["files"]["textures/stone.png"]

    descriptor = fixture_pack / "materials/dark_rock.toml"
    descriptor.write_text(descriptor.read_text().replace("604E40FF", "53515CFF"))
    retinted = generate("retinted", "--material", "dark_rock")

    assert retinted["recipes"]["stone"] != targeted["recipes"]["stone"]
    assert retinted["files"]["textures/stone.png"] != targeted["files"]["textures/stone.png"]
    assert retinted["recipe_sha256"] != targeted["recipe_sha256"]


def test_multiple_model_directories_are_rejected(fixture_pack, capsys):
    args = [*_generate_args(fixture_pack), "--model-dir", "one", "--model-dir", "two",
            "--output-dir", str(fixture_pack.parent / "generated")]

    assert main(args) != 0
    assert "--model-dir may be given only once" in capsys.readouterr().err


def test_validate_requires_the_generated_dir(capsys):
    assert main(["validate"]) != 0
    assert "--generated-dir" in capsys.readouterr().err


def test_pack_requires_the_generated_dir(capsys):
    assert main(["pack", "--output-dir", "packed"]) != 0
    assert "--generated-dir" in capsys.readouterr().err


def test_cook_requires_the_generated_dir(capsys):
    assert main(["cook", "--output-dir", "cooked"]) != 0
    assert "--generated-dir" in capsys.readouterr().err
