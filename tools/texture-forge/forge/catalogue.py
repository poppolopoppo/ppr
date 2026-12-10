"""Read the material and texture registrations of a single worldgen pack."""

import hashlib
from collections.abc import Callable, Mapping
from dataclasses import dataclass
from io import BytesIO
from pathlib import Path

from PIL import Image, ImageStat

try:
    import tomllib
except ModuleNotFoundError:  # Python 3.10
    import tomli as tomllib

from .generated import read_file, read_record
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
    source_relative: Path
    role: str
    source_path: Path

    @property
    def source_basename(self) -> str:
        return self.source_relative.name

    @property
    def input_relative(self) -> Path:
        return self.source_relative.with_suffix(".png")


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
    if resolved != path:
        raise ValueError(f"{location}: pack path uses a symlink: {value}")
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
    return TextureBinding(key, path, source.relative_to(root), role, source)


@dataclass(frozen=True)
class Catalogue:
    pack_id: str
    materials: Mapping[str, Material]
    textures: Mapping[str, TextureBinding]
    descriptor_hashes: Mapping[Path, str]

    @classmethod
    def load(cls, paths: ForgePaths) -> "Catalogue":
        root = paths.pack_root.resolve()
        require_no_pending(root)
        return cls.read(root, Path.read_bytes)

    @classmethod
    def read(cls, root: Path, read_bytes: Callable[[Path], bytes]) -> "Catalogue":
        descriptor_hashes = {}

        def read_toml(path: Path) -> dict:
            content = read_bytes(path)
            descriptor_hashes[path] = hashlib.sha256(content).hexdigest()
            return tomllib.loads(content.decode("utf-8"))

        manifest_path = _pack_path(root, "pack.toml", str(root))
        manifest = read_toml(manifest_path)

        materials: dict[str, Material] = {}
        textures: dict[str, TextureBinding] = {}
        payloads: dict[str, TextureBinding] = {}
        for key, entry in manifest.get("assets", {}).items():
            kind = entry["kind"]
            if kind not in ("sim.material", "image.texture"):
                continue

            path = _pack_path(root, entry["descriptor"], f"{manifest_path}: assets.{key}.descriptor")
            descriptor = read_toml(path)
            if kind == "sim.material":
                materials[key] = Material(key, path, descriptor["representation"], descriptor.get("appearance", {}))
            else:
                texture = _texture_binding(root, key, path, descriptor)
                folded = texture.source_relative.as_posix().casefold()
                existing = payloads.setdefault(folded, texture)
                if existing.source_relative != texture.source_relative or existing.role != texture.role:
                    raise ValueError(f"{texture.source_relative}: conflicting texture binding with {existing.key}")
                textures[key] = texture

        return cls(manifest["pack_id"], materials, textures, descriptor_hashes)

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


def _png_mean(content: bytes, relative: str, *, colour: bool) -> list[float]:
    modes = ("RGB", "RGBA") if colour else ("L",)
    with Image.open(BytesIO(content)) as image:
        if image.format != "PNG" or image.mode not in modes or image.n_frames != 1:
            raise ValueError(f"{relative}: expected a generated {'RGB' if colour else 'grayscale'} PNG")
        averages = ImageStat.Stat(image).mean
    return [average / 255.0 for average in averages[:3]]


def authored_report(catalogue: Catalogue, generated: Path) -> Mapping[str, Mapping[str, object]]:
    """Pair authored values with normalized byte means from this run's PNGs."""
    root = Path(generated).resolve()
    record = read_record(root, catalogue.pack_id)
    touched = record.get("materials")
    if not isinstance(touched, list) or any(not isinstance(ident, str) for ident in touched):
        raise ValueError(f"{root / 'generation.json'}: invalid generated material list")

    stems = catalogue.colour_stems()
    report = {}
    means = {}
    for ident in touched:
        if ident not in stems:
            raise ValueError(f"{ident}: generated material has no local colour binding")
        material = catalogue.material(ident)
        stem = stems[ident]
        if stem not in means:
            colour = f"textures/{stem}.png"
            roughness = f"planes/{stem}/roughness.png"
            rgb_mean = _png_mean(read_file(root, record, colour), colour, colour=True)
            roughness_mean = None
            if roughness in record["files"]:
                roughness_mean, = _png_mean(read_file(root, record, roughness), roughness, colour=False)
            means[stem] = rgb_mean, roughness_mean

        rgb_mean, roughness_mean = means[stem]
        report[ident] = {
            "roughness": material.appearance.get("roughness"),
            "map_roughness_mean": roughness_mean,
            "color_rgba": material.appearance.get("color_rgba"),
            "map_rgb_mean": rgb_mean,
        }
    return report


def background_binding(catalogue: Catalogue, name: str) -> tuple[str, TextureBinding]:
    """Resolve an authored backdrop stem (the source basename) to its colour key."""
    matches = [(key, binding) for key, binding in catalogue.textures.items()
               if (binding.role == "colour" and name.startswith("background_")
                   and Path(binding.source_basename).stem == name)]
    if not matches:
        raise ValueError(f"unknown background {name!r}")
    if len(matches) > 1:
        raise ValueError(f"ambiguous background {name!r}: {', '.join(key for key, _ in matches)}")
    return matches[0]
