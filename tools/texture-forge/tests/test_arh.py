import hashlib
import json
from dataclasses import replace
from io import BytesIO

import numpy as np
import pytest
from PIL import Image

from forge.catalogue import Catalogue
from forge.cli import main
from forge.cook.arh import ARH_PLANES, ArhPackError, build, validate
from forge.paths import resolve


@pytest.fixture
def arh_run(fixture_pack, request):
    catalogue = Catalogue.load(resolve(repo_root=fixture_pack.parent, pack_root=fixture_pack))
    stem = getattr(request, "param", "stone")
    if stem == "water":
        original = catalogue.textures["arh_stone"]
        binding = replace(original, key="arh_water",
                          source_relative=original.source_relative.with_name("arh_water.dds"),
                          source_path=original.source_path.with_name("arh_water.dds"))
        catalogue = replace(catalogue, textures={"arh_water": binding})
    generated = fixture_pack.parent / "generated"
    directory = generated / "planes" / stem
    directory.mkdir(parents=True)
    planes = {
        "ao": [[7, 51], [93, 255]],
        "roughness": [[24, 111], [203, 0]],
        "height": [[71, 61], [5, 3]],
        "emissive": [[[0, 35, 13], [91, 7, 4]], [[0, 0, 0], [7, 16, 212]]],
    }

    def write_record():
        signatures = {
            path.relative_to(generated).as_posix(): hashlib.sha256(path.read_bytes()).hexdigest()
            for path in directory.glob("*.png")
        }
        (generated / "generation.json").write_text(
            json.dumps({"schema_version": 1, "pack_id": catalogue.pack_id, "files": signatures}), encoding="utf-8",
        )

    for name, pixels in planes.items():
        Image.fromarray(np.array(pixels, dtype=np.uint8)).save(directory / f"{name}.png")
    write_record()
    return catalogue, generated, directory, planes, write_record


def test_arh_planes():
    assert ARH_PLANES == ("ao", "roughness", "height", "emissive")


def test_pack_preserves_rgb_and_defaults_to_full_alpha(arh_run):
    catalogue, generated, _, planes, _ = arh_run
    candidates = build(generated, catalogue)
    validate(candidates, catalogue)

    (candidate,) = candidates
    assert (candidate.stem, candidate.ident) == ("stone", "arh_stone")
    assert b'source = "textures/arh_stone.dds"' in candidate.descriptor
    assert b'role = "surface"' in candidate.descriptor
    with Image.open(BytesIO(candidate.png)) as image:
        rgba = np.asarray(image)
    np.testing.assert_array_equal(rgba[..., :3], np.dstack([planes[name] for name in ARH_PLANES[:3]]))
    np.testing.assert_array_equal(rgba[..., 3], np.full((2, 2), 255))


@pytest.mark.parametrize("arh_run", ["water"], indirect=True)
@pytest.mark.parametrize("green,gain", [([[24, 26], [36, 23]], 4), ([[24, 26], [64, 23]], 1)])
def test_water_uses_roughness_headroom_without_clipping(arh_run, green, gain):
    catalogue, generated, directory, planes, write_record = arh_run
    Image.fromarray(np.array(green, dtype=np.uint8)).save(directory / "roughness.png")
    write_record()

    (candidate,) = build(generated, catalogue)
    with Image.open(BytesIO(candidate.png)) as image:
        rgba = np.asarray(image)
    np.testing.assert_array_equal(rgba[..., 1], np.array(green) * gain)
    np.testing.assert_array_equal(rgba[..., 0], planes["ao"])
    np.testing.assert_array_equal(rgba[..., 2], planes["height"])
    np.testing.assert_array_equal(rgba[..., 3], np.full((2, 2), 255))


def test_emissive_mask_uses_max_rgb(arh_run):
    catalogue, generated, _, _, _ = arh_run
    candidates = build(generated, catalogue, mask_stems={"stone"})
    validate(candidates, catalogue)

    with Image.open(BytesIO(candidates[0].png)) as image:
        np.testing.assert_array_equal(np.asarray(image)[..., 3], [[35, 91], [0, 212]])


@pytest.mark.parametrize("missing", ["ao", "emissive"])
def test_missing_plane_is_rejected(arh_run, missing):
    catalogue, generated, directory, _, write_record = arh_run
    (directory / f"{missing}.png").unlink()
    write_record()

    with pytest.raises(ArhPackError, match=rf"stone.*{missing}"):
        build(generated, catalogue, mask_stems={"stone"})


def test_black_emissive_mask_is_rejected(arh_run):
    catalogue, generated, directory, _, write_record = arh_run
    Image.new("RGB", (2, 2)).save(directory / "emissive.png")
    write_record()

    with pytest.raises(ArhPackError, match="stone.*black"):
        build(generated, catalogue, mask_stems={"stone"})


def test_wrong_dimensions_are_rejected(arh_run):
    catalogue, generated, directory, _, write_record = arh_run
    Image.new("L", (1, 2)).save(directory / "roughness.png")
    write_record()

    with pytest.raises(ArhPackError, match="roughness.*dimensions"):
        build(generated, catalogue)


def test_non_grayscale_scalar_is_rejected(arh_run):
    catalogue, generated, directory, _, write_record = arh_run
    Image.new("RGB", (2, 2), (0, 7, 0)).save(directory / "ao.png")
    write_record()

    with pytest.raises(ArhPackError, match="ao.*grayscale"):
        build(generated, catalogue)


def test_mixed_run_plane_is_rejected(arh_run):
    catalogue, generated, directory, _, _ = arh_run
    Image.new("L", (2, 2), 31).save(directory / "height.png")

    with pytest.raises(ArhPackError, match="height.*hash"):
        build(generated, catalogue)


def test_cli_writes_only_packed_pngs(arh_run, fixture_pack):
    _, generated, _, _, _ = arh_run
    before = {path: path.read_bytes() for path in fixture_pack.rglob("*") if path.is_file()}
    args = ["pack", "--repo-root", str(fixture_pack.parent), "--pack-root", str(fixture_pack),
            "--generated-dir", str(generated)]

    assert main(args) == 0
    packed = generated.with_name("packed")
    assert {path.relative_to(packed).as_posix() for path in packed.rglob("*") if path.is_file()} == {
        "textures/arh_stone.png", "packing.json",
    }
    assert {path: path.read_bytes() for path in fixture_pack.rglob("*") if path.is_file()} == before
