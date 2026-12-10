import base64
import io
import json
import runpy
import subprocess
import sys
from pathlib import Path

import pytest
from PIL import Image


ROOT = Path(__file__).resolve().parents[3]
PREVIEW = ROOT / "tools/texture-forge/qa_preview.py"
PACK = ROOT / "assets/worldgen/default"


def test_preview_uses_installed_dds_and_exact_material_names(tmp_path):
    output = tmp_path / "preview.html"
    result = subprocess.run(
        [sys.executable, str(PREVIEW), "--pack", str(PACK), "--out", str(output),
         "--materials", "uranium_ore,showcase_housing", "--exact"],
        capture_output=True, text=True, timeout=30, check=False,
    )
    assert result.returncode == 0, result.stderr
    html = output.read_text(encoding="utf-8")
    data = json.loads(html.split('id="material-data">', 1)[1].split("</script>", 1)[0])
    assert [row["name"] for row in data["materials"]] == ["uranium_ore", "showcase_housing"]
    ore, housing = data["materials"]
    assert set(ore["images"]) == {
        "albedo", "normal", "opacity", "ao", "roughness", "height", "emissive", "emissive_mask",
    }
    assert 0 < ore["rghRef"] <= 1
    assert set(housing["images"]) == {"albedo", "normal", "opacity"}
    assert all(value.startswith("data:image/webp;base64,") for row in data["materials"] for value in row["images"].values())
    assert list(tmp_path.iterdir()) == [output]


def test_preview_shows_raw_emission_mask_and_unmasked_authored_emission():
    build = runpy.run_path(str(PREVIEW))["build_data"]
    ore, lamp = build(PACK, ["uranium_ore", "lab_emitter"], exact=True)["materials"]

    def pixels(row, channel):
        blob = base64.b64decode(row["images"][channel].split(",", 1)[1])
        with Image.open(io.BytesIO(blob)) as image:
            return image.getchannel("R").getextrema()

    assert pixels(ore, "emissive_mask") == (0, 123)
    assert pixels(ore, "emissive") == (0, 0)
    assert "emissive_mask" not in lamp["images"]
    assert pixels(lamp, "emissive") == (255, 255)


def test_preview_defaults_emission_strength_to_one(tmp_path):
    (tmp_path / "pack.toml").write_text("""
pack_id = "preview"
[assets.lamp]
kind = "sim.material"
descriptor = "lamp.toml"
[assets.white]
kind = "image.texture"
descriptor = "white.toml"
""")
    (tmp_path / "lamp.toml").write_text("""
schema_version = 1
element = "element_masonry"
representation = "terrain"
diggable = true
[appearance]
albedo_texture = "white"
emissive_r = 1.0
""")
    (tmp_path / "white.toml").write_text('schema_version = 1\nrole = "colour"\nsource = "white.dds"\n')
    (tmp_path / "white.dds").write_bytes((PACK / "textures/lab_white.dds").read_bytes())

    build = runpy.run_path(str(PREVIEW))["build_data"]
    lamp, = build(tmp_path)["materials"]
    blob = base64.b64decode(lamp["images"]["emissive"].split(",", 1)[1])
    with Image.open(io.BytesIO(blob)) as image:
        assert image.getpixel((0, 0)) == (255, 0, 0)


def test_preview_dds_role_and_mip_are_checked():
    decode = runpy.run_path(str(PREVIEW))["decode_dds"]
    surface = PACK / "textures/arh_uranium_ore.dds"
    assert decode(surface, "surface", last_mip=True).size == (1, 1)
    with pytest.raises(ValueError, match="expected normal DDS"):
        decode(surface, "normal")


def test_preview_decodes_octahedral_bc5_normals():
    decode = runpy.run_path(str(PREVIEW))["decode_normal"]
    normal = decode(Image.new("RGBA", (1, 1), (191, 191, 0, 255)))
    assert normal.getpixel((0, 0)) == (218, 218, 128)
