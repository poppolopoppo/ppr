import hashlib
import json

import pytest
from PIL import Image

from forge.catalogue import Catalogue, authored_report
from forge.cli import main
from forge.paths import resolve


@pytest.fixture
def authored_pack(fixture_pack):
    path = fixture_pack / "materials/glow_rock.toml"
    path.write_bytes(path.read_bytes() + b"roughness = 0.175\n")
    return fixture_pack, path


def test_reports_authored_values_and_generated_means_for_touched_material_only(authored_pack):
    pack, material = authored_pack
    before = material.read_bytes()
    catalogue = Catalogue.load(resolve(repo_root=pack.parent, pack_root=pack))
    generated = pack.parent / "generated"
    colour = generated / "textures/stone.png"
    roughness = generated / "planes/stone/roughness.png"
    colour.parent.mkdir(parents=True)
    roughness.parent.mkdir(parents=True)
    colour_map = Image.new("RGBA", (2, 1))
    colour_map.putdata([(0, 153, 51, 0), (255, 51, 102, 255)])
    colour_map.save(colour)
    roughness_map = Image.new("L", (2, 1))
    roughness_map.putdata([0, 255])
    roughness_map.save(roughness)
    record = {
        "schema_version": 1, "pack_id": catalogue.pack_id, "materials": ["glow_rock"],
        "files": {path.relative_to(generated).as_posix(): hashlib.sha256(path.read_bytes()).hexdigest()
                  for path in (colour, roughness)},
    }
    (generated / "generation.json").write_text(json.dumps(record), encoding="utf-8")

    report = authored_report(catalogue, generated)

    assert list(report) == ["glow_rock"]  # dark_rock shares the colour texture but was not generated.
    assert report["glow_rock"] == {
        "roughness": 0.175, "map_roughness_mean": 0.5,
        "color_rgba": "8A6B52FF", "map_rgb_mean": [0.5, 0.4, 0.3],
    }
    assert material.read_bytes() == before


def test_generate_writes_report_without_rewriting_materials(authored_pack):
    pack, material = authored_pack
    before = {path: path.read_bytes() for path in pack.rglob("*.toml")}
    generated = pack.parent / "generated"
    args = ["generate", "--repo-root", str(pack.parent), "--pack-root", str(pack),
            "--output-dir", str(generated), "--material", "glow_rock", "--mode", "procedural"]

    assert main(args) == 0
    report = json.loads((generated / "report.json").read_bytes())
    assert list(report) == ["glow_rock"]
    row = report["glow_rock"]
    assert row["roughness"] == 0.175
    assert row["color_rgba"] == "8A6B52FF"
    assert row["map_roughness_mean"] != row["roughness"]
    assert len(row["map_rgb_mean"]) == 3
    assert material.read_bytes() == before[material]
    assert {path: path.read_bytes() for path in pack.rglob("*.toml")} == before
