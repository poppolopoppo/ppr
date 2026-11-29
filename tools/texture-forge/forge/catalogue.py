"""Read the material and texture registrations of a single worldgen pack."""

from collections.abc import Mapping
from dataclasses import dataclass
from pathlib import Path

try:
    import tomllib
except ModuleNotFoundError:  # Python 3.10
    import tomli as tomllib

from .paths import ForgePaths
from .publish.receipt import require_no_pending


@dataclass(frozen=True)
class Material:
    ident: str
    path: Path
    representation: str
    appearance: Mapping[str, object]


@dataclass(frozen=True)
class TextureBinding:
    key: str
    descriptor_path: Path
    source_basename: str
    role: str


def _pack_path(root: Path, value: str, location: str) -> Path:
    if (
        not isinstance(value, str)
        or "\\" in value
        or ":" in value
        or any(part in ("", ".", "..") for part in value.split("/"))
    ):
        raise ValueError(f"{location}: expected a pack-relative path")

    path = root / value
    resolved = path.resolve()
    if resolved == root or not resolved.is_relative_to(root):
        raise ValueError(f"{location}: path escapes the pack root: {value}")
    return path


def _read_toml(path: Path) -> dict:
    with path.open("rb") as file:
        return tomllib.load(file)


def _texture_binding(root: Path, key: str, path: Path, descriptor: dict) -> TextureBinding:
    if descriptor.keys() != {"schema_version", "source", "role"}:
        raise ValueError(f"{path}: expected exactly schema_version, source, and role")
    version = descriptor["schema_version"]
    if type(version) is not int or version != 1:
        raise ValueError(f"{path}: schema_version must be the integer 1")
    role = descriptor["role"]
    if role not in ("colour", "normal", "surface"):
        raise ValueError(f"{path}: unknown texture role {role!r}")

    source = _pack_path(root, descriptor["source"], f"{path}: source")
    if source.suffix != ".dds":
        raise ValueError(f"{path}: source must have a .dds extension")
    return TextureBinding(key, path, source.name, role)


@dataclass(frozen=True)
class Catalogue:
    pack_id: str
    materials: Mapping[str, Material]
    textures: Mapping[str, TextureBinding]

    @classmethod
    def load(cls, paths: ForgePaths) -> "Catalogue":
        root = paths.pack_root.resolve()
        require_no_pending(root)
        manifest_path = _pack_path(root, "pack.toml", str(root))
        manifest = _read_toml(manifest_path)

        materials: dict[str, Material] = {}
        textures: dict[str, TextureBinding] = {}
        for key, entry in manifest.get("assets", {}).items():
            kind = entry["kind"]
            if kind not in ("sim.material", "image.texture"):
                continue

            path = _pack_path(root, entry["descriptor"], f"{manifest_path}: assets.{key}.descriptor")
            descriptor = _read_toml(path)
            if kind == "sim.material":
                materials[key] = Material(key, path, descriptor["representation"], descriptor.get("appearance", {}))
            else:
                textures[key] = _texture_binding(root, key, path, descriptor)

        return cls(manifest["pack_id"], materials, textures)

    def material(self, ident: str) -> Material:
        return self.materials[ident]

    def colour_stems(self) -> dict[str, str]:
        """Map material IDs to the source stems of their local albedo textures."""
        stems = {}
        for ident, material in self.materials.items():
            reference = material.appearance.get("albedo_texture")
            if reference is None:
                continue

            owner, separator, key = reference.rpartition(":")
            if separator and owner != self.pack_id:
                continue
            texture = self.textures.get(key)
            if texture is None or texture.role != "colour":
                raise ValueError(f"{material.path}: no local colour texture for albedo_texture {reference!r}")

            stems[ident] = Path(texture.source_basename).stem
        return stems

    def emitting_stems(self) -> set[str]:
        """Return material IDs with authored, nonzero emission."""
        emitting = set()
        for ident, material in self.materials.items():
            appearance = material.appearance
            rgb = appearance.get("emissive_rgb")
            if rgb is None:
                # PPR material descriptors author the three channels separately.
                rgb = (appearance.get("emissive_r", 0), appearance.get("emissive_g", 0), appearance.get("emissive_b", 0))
            if appearance.get("emissive_strength", 0) > 0 and any(rgb):
                emitting.add(ident)
        return emitting
