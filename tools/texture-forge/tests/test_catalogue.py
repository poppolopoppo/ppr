import pytest

from forge.catalogue import Catalogue
from forge.paths import resolve


@pytest.fixture
def pack_paths(fixture_pack):
    return resolve(repo_root=fixture_pack.parent, pack_root=fixture_pack)


def test_loads_registered_textures_without_opening_dds_payloads(pack_paths):
    catalogue = Catalogue.load(pack_paths)

    assert catalogue.pack_id == "forge.fixture"
    assert {
        key: (binding.key, binding.descriptor_path, binding.source_basename, binding.role)
        for key, binding in catalogue.textures.items()
    } == {
        "rock_albedo": (
            "rock_albedo", pack_paths.pack_root / "textures/colour.toml", "stone.dds", "colour",
        ),
        "rock_normal": (
            "rock_normal", pack_paths.pack_root / "textures/normal.toml", "stone_n.dds", "normal",
        ),
        "arh_stone": (
            "arh_stone", pack_paths.pack_root / "textures/surface.toml", "arh_stone.dds", "surface",
        ),
    }


def test_material_lookup_preserves_authored_appearance(pack_paths):
    material = Catalogue.load(pack_paths).material("glow_rock")

    assert material.ident == "glow_rock"
    assert material.path == pack_paths.pack_root / "materials/glow_rock.toml"
    assert material.representation == "terrain"
    assert material.appearance["albedo_texture"] == "forge.fixture:rock_albedo"
    assert material.appearance["normal_texture"] == "rock_normal"
    assert material.appearance["surface_texture"] == "arh_stone"


def test_colour_stems_follow_shared_albedo_links(pack_paths):
    assert Catalogue.load(pack_paths).colour_stems() == {"glow_rock": "stone", "dark_rock": "stone"}


def test_emitting_stems_are_material_ids(pack_paths):
    assert Catalogue.load(pack_paths).emitting_stems() == {"glow_rock"}


def test_nonzero_rgb_with_zero_strength_does_not_emit(pack_paths):
    material = pack_paths.pack_root / "materials/glow_rock.toml"
    material.write_text(
        material.read_text(encoding="utf-8").replace("emissive_strength = 2.0", "emissive_strength = 0.0"),
        encoding="utf-8",
    )

    assert Catalogue.load(pack_paths).emitting_stems() == set()


def test_authored_rgb_channels_are_used_for_emission(pack_paths):
    material = pack_paths.pack_root / "materials/glow_rock.toml"
    material.write_text(
        material.read_text(encoding="utf-8").replace("emissive_rgb = [1.0, 0.25, 0.0]", "emissive_g = 0.25"),
        encoding="utf-8",
    )

    assert Catalogue.load(pack_paths).emitting_stems() == {"glow_rock"}


@pytest.mark.parametrize(
    "descriptor",
    [
        'schema_version = 1\nsource = "textures/stone.png"\ninterpretation = "color"\n',
        'schema_version = 1\nsource = "textures/stone.dds"\nrole = "colour"\nmip_policy = "mitchell"\n',
        'schema_version = 1\nsource = "textures/stone.dds"\n',
        'schema_version = 1\nsource = "textures/stone.dds"\nrole = "color"\n',
        'schema_version = 2\nsource = "textures/stone.dds"\nrole = "colour"\n',
        'schema_version = true\nsource = "textures/stone.dds"\nrole = "colour"\n',
        'schema_version = 1\nsource = "textures/stone.png"\nrole = "colour"\n',
    ],
    ids=["legacy", "unknown-field", "missing-role", "wrong-role", "wrong-version", "boolean-version", "png"],
)
def test_texture_descriptor_requires_the_final_schema(pack_paths, descriptor):
    (pack_paths.pack_root / "textures/colour.toml").write_text(descriptor, encoding="utf-8")

    with pytest.raises(ValueError, match="colour.toml"):
        Catalogue.load(pack_paths)


@pytest.mark.parametrize("source", ["../outside.dds", "/absolute.dds", "linked/outside.dds"])
def test_texture_source_must_be_pack_relative_and_contained(pack_paths, source):
    root = pack_paths.pack_root
    (root / "linked").symlink_to(root.parent, target_is_directory=True)
    (root / "textures/colour.toml").write_text(
        f'schema_version = 1\nsource = "{source}"\nrole = "colour"\n', encoding="utf-8",
    )

    with pytest.raises(ValueError, match="colour.toml.*source"):
        Catalogue.load(pack_paths)
