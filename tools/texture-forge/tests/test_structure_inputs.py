import json
import math
import shutil
import subprocess
import sys
from pathlib import Path

import pytest
from PIL import Image

from forge.catalogue import tomllib
from forge.cli import main

FORGE = Path(__file__).resolve().parents[1]
REPO = FORGE.parents[1]
PACK = REPO / "assets/worldgen/default"
STRUCTURE = FORGE / "authoring/structure"
GENERATOR = REPO / "scripts/Generate-WorldgenAssets.py"
REWRITE = FORGE / "one_off/rewrite_descriptors.py"

ALPHA = {
    "frontier": (0, 0, 158, 255),
    "hollows": (0, 204, 158, 255),
    "lighting_showcase": (0, 0, 158, 255),
}
ALPHA_RANGE = {"backwall": (0, 115), "caverns": (0, 204), "formations": (0, 158), "distant": (255, 255)}
SHOWCASE = {
    "showcase_housing": (229, 234, 238, 255),
    "showcase_housing_normal": (127, 128, 255, 255),
    "showcase_tread": (240, 244, 249, 255),
    "showcase_tread_normal": (149, 150, 251, 255),
    "showcase_pipe_horizontal": (228, 233, 237, 255),
    "showcase_pipe_horizontal_normal": (140, 122, 254, 255),
    "showcase_pipe_vertical": (228, 233, 237, 255),
    "showcase_pipe_vertical_normal": (120, 134, 255, 255),
}


def test_authoring_contains_only_structure_inputs_with_pinned_pixels():
    expected = {"structure/calibration.toml"}
    for profile, samples in ALPHA.items():
        for (layer, extent), pixel in zip(ALPHA_RANGE.items(), samples):
            relative = f"backgrounds/background_{profile}_{layer}_alpha.png"
            with Image.open(STRUCTURE / relative) as image:
                assert (image.mode, image.size, image.getextrema(), image.getpixel((123, 234))) == (
                    "L", (512, 512), extent, pixel,
                )
            expected.add(f"structure/{relative}")

    for stem, pixel in SHOWCASE.items():
        with Image.open(STRUCTURE / "showcase" / f"{stem}.png") as image:
            assert (image.mode, image.size, image.getpixel((63, 67))) == ("RGBA", (128, 128), pixel)
        expected.add(f"structure/showcase/{stem}.png")

    authoring = STRUCTURE.parent
    assert {path.relative_to(authoring).as_posix() for path in authoring.rglob("*") if path.is_file()} == expected


def test_background_and_terrain_calibration_is_complete():
    calibration = tomllib.loads((STRUCTURE / "calibration.toml").read_text(encoding="utf-8"))
    targets = calibration["background_luminance"]
    assert set(targets) == {f"background_{profile}_{layer}" for profile in ALPHA for layer in ALPHA_RANGE}
    for values in targets.values():
        assert len(values) == 7 and values == sorted(values)
        assert all(math.isfinite(value) and 0 <= value <= 1 for value in values)
        codes = [value * 255.0 for value in values]
        assert all(112 <= code <= 184 for code in codes), codes
    # authored pale backdrop targets, pinned in 8-bit sRGB codes
    authored = {
        "background_frontier_distant": [150, 152, 155, 158, 161, 164, 166],
        "background_frontier_caverns": [141, 144, 149, 153, 157, 162, 165],
        "background_hollows_formations": [127, 132, 138, 144, 150, 156, 161],
        "background_lighting_showcase_backwall": [145, 148, 151, 155, 159, 162, 165],
    }
    for stem, codes in authored.items():
        assert [round(value * 255.0, 3) for value in targets[stem]] == codes
    depth = calibration["normal_depth"]
    assert len(depth) == 63 and all(math.isfinite(value) and 0 < value <= 1 for value in depth.values())
    assert depth["water"] == pytest.approx(0.05178367)
    assert depth["azurite"] == pytest.approx(0.53985417)


def test_preflight_sidecar_inventory_is_covered_by_verified_archive():
    provenance = json.loads((FORGE / "provenance.json").read_bytes())
    archive = provenance["superseded_reference"]
    assert archive["verified"] and archive["disposition"] == "superseded"
    assert len(archive["manifest_sha256"]) == 64
    assert archive["counts"]["live_default_unregistered_sidecar_pngs"] == 630
    assert archive["counts"]["live_default_texture_tomls"] == 826


@pytest.mark.parametrize("location,diagnostic", [
    ("omitted", "--output-dir"), ("live", "outside assets/worldgen"), ("linked-textures", "symlinked textures"),
])
def test_procedural_generator_requires_safe_explicit_output(tmp_path, location, diagnostic):
    source = tmp_path / "pack"
    source.mkdir()
    (source / "pack.toml").write_text('schema_version = 1\npack_id = "fixture"\n[assets]\n', encoding="utf-8")
    options = []
    if location == "live":
        options = ["--output-dir", str(PACK)]
    elif location == "linked-textures":
        scratch = tmp_path / "scratch"
        scratch.mkdir()
        (scratch / "textures").symlink_to(PACK / "textures", target_is_directory=True)
        options = ["--output-dir", str(scratch)]
    result = subprocess.run([sys.executable, str(GENERATOR), "--pack-root", str(source), *options],
                            capture_output=True, text=True)
    assert result.returncode != 0
    assert diagnostic in result.stderr


def test_background_descriptor_cannot_escape_the_output_tree(tmp_path):
    pack = tmp_path / "pack"
    output = tmp_path / "output"
    pack.mkdir()
    (output / "textures/background_frontier_layer").mkdir(parents=True)
    files = {
        "pack.toml": """schema_version = 1
pack_id = "fixture"
[assets.world]
kind = "sim.world"
descriptor = "world.toml"
[assets.stack]
kind = "colony.background"
descriptor = "stack.toml"
[assets.background]
kind = "image.texture"
descriptor = "background.toml"
""",
        "world.toml": """schema_version = 1
semantic_key = "frontier"
[appearance]
background_stack = "stack"
[palette.materials]
""",
        "stack.toml": """schema_version = 1
[definition.layers."layer/../../../escaped"]
texture = "background"
order = 0
""",
        "background.toml": """schema_version = 1
source = "textures/background_frontier_layer/../../../escaped.dds"
role = "colour"
""",
    }
    for name, text in files.items():
        (pack / name).write_text(text, encoding="utf-8")

    result = subprocess.run([sys.executable, str(GENERATOR), "--pack-root", str(pack), "--output-dir", str(output),
                             "--background", "frontier"], capture_output=True, text=True)
    assert result.returncode != 0
    assert "requires its shipped texture path" in result.stderr
    assert not (tmp_path / "escaped.png").exists()


def test_rewrite_keeps_pack_keys_filenames_and_manifest_bytes(tmp_path):
    scratch = tmp_path / "final"
    result = subprocess.run([sys.executable, str(REWRITE), "--output-dir", str(scratch)],
                            capture_output=True, text=True)
    assert result.returncode == 0, result.stderr

    manifest = (PACK / "pack.toml").read_bytes()
    assert len(manifest) == 72_180
    assert (scratch / "pack.toml").read_bytes() == manifest
    assets = tomllib.loads(manifest.decode("utf-8"))["assets"]
    bindings = {key: row["descriptor"] for key, row in assets.items() if row["kind"] == "image.texture"}
    assert len(bindings) == 196
    roles = {"color": "colour", "normal": "normal", "data": "surface"}
    for relative in bindings.values():
        previous = tomllib.loads((PACK / relative).read_text(encoding="utf-8"))
        current = tomllib.loads((scratch / relative).read_text(encoding="utf-8"))
        assert current == {"schema_version": 1, "source": str(Path(previous["source"]).with_suffix(".dds").as_posix()),
                           "role": roles[previous["interpretation"]]}
    assert (scratch / "textures/glass.png").read_bytes() == (PACK / "textures/glass.png").read_bytes()

    for path in (PACK, scratch):
        output = tmp_path / f"generated-{path.name}"
        result = subprocess.run([sys.executable, str(GENERATOR), "--pack-root", str(path),
                                 "--output-dir", str(output), "--material", "glass"],
                                capture_output=True, text=True)
        assert result.returncode == 0, result.stderr
        assert {file.name for file in (output / "textures").iterdir()} == {"glass.png", "glass_normal.png"}
    for file in ("glass.png", "glass_normal.png"):
        assert (tmp_path / "generated-default/textures" / file).read_bytes() == (
            tmp_path / "generated-final/textures" / file
        ).read_bytes()


def test_structure_generates_without_pack_payloads_and_reports_missing_input(tmp_path, capsys):
    pack = tmp_path / "pack"
    (pack / "textures").mkdir(parents=True)
    stems = list(SHOWCASE) + [f"background_{profile}_{layer}" for profile in ALPHA for layer in ALPHA_RANGE]
    manifest = ['schema_version = 1', 'pack_id = "fixture"']
    for stem in stems:
        role = "normal" if stem.endswith("_normal") else "colour"
        manifest.extend([f"[assets.{stem}]", 'kind = "image.texture"', f'descriptor = "textures/{stem}.toml"'])
        (pack / "textures" / f"{stem}.toml").write_text(
            f'schema_version = 1\nsource = "textures/{stem}.dds"\nrole = "{role}"\n', encoding="utf-8",
        )
    (pack / "pack.toml").write_text("\n".join(manifest) + "\n", encoding="utf-8")
    authoring = tmp_path / "authoring"
    shutil.copytree(STRUCTURE, authoring / "structure")
    args = ["generate", "--repo-root", str(tmp_path), "--pack-root", "pack", "--authoring-root", "authoring",
            "--mode", "procedural"]
    assert main([*args, "--output-dir", "generated"]) == 0
    output = tmp_path / "generated/textures"
    assert {path.stem for path in output.glob("*.png")} == set(stems)
    for stem in stems:
        with Image.open(output / f"{stem}.png") as image:
            if stem.startswith("background_"):
                with Image.open(STRUCTURE / "backgrounds" / f"{stem}_alpha.png") as stencil:
                    assert image.getchannel("A").tobytes() == stencil.tobytes()
            elif stem.endswith("_normal"):
                with Image.open(STRUCTURE / "showcase" / f"{stem}.png") as original:
                    assert image.convert("RGB").tobytes() == original.convert("RGB").tobytes()

    (authoring / "structure/showcase/showcase_housing.png").unlink()
    assert main([*args, "--output-dir", "incomplete"]) != 0
    assert "showcase_housing.png" in capsys.readouterr().err
    assert not (tmp_path / "incomplete").exists()
