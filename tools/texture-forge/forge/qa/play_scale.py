"""Review cooked materials with Grid texture sampling under fixed studio lights."""

import hashlib
import json
import math
import struct
from functools import lru_cache
from io import BytesIO
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw

from ..catalogue import Catalogue, Material, _read_toml
from ..color import gray, hex_mean, linear_to_srgb, srgb_to_linear
from ..compare import _font
from ..cook import dds
from ..paths import ForgePaths
from ..run import _binding, _scratch_destination
from ..structure import GASES

PERIOD_PIXELS = (18, 37)
SWATCH_EDGE = 111
ROW_HEIGHT = 116
LABEL_WIDTH = 120
HEADER_HEIGHT = 30
CELL_SIZE_M = 1.0 / 3.0
LIGHTS = ("neutral", "raking")
SLOTS = (("albedo_texture", "colour"), ("normal_texture", "normal"), ("surface_texture", "surface"))


def _decode(content: bytes, role: str) -> tuple[np.ndarray, ...]:
    info = dds.parse(content)
    if info.dxgi != dds.DXGI[role]:
        raise ValueError(f"expected a {role} DDS, got DXGI {info.dxgi}")

    offset = dds.HEADER_SIZE
    mip_header = bytearray(content[:offset])
    struct.pack_into("<I", mip_header, 28, 1)
    levels = []
    for width, height in info.levels:
        size = dds._slice_bytes(width, height)
        # Pillow decodes the first surface. Point it at each stored mip without
        # rescaling compressed images or treating block padding as texels.
        struct.pack_into("<3I", mip_header, 12, height, width, size)
        with Image.open(BytesIO(bytes(mip_header) + content[offset:offset + size])) as image:
            pixels = np.asarray(image.convert("RGBA"), dtype=np.float32) / 255.0
        if role == "colour":
            pixels[..., :3] = srgb_to_linear(pixels[..., :3])
        levels.append(pixels)
        offset += size

    return tuple(levels)


def _bilinear(level: np.ndarray, uv: np.ndarray) -> np.ndarray:
    height, width = level.shape[:2]
    texels = uv * (width, height) - 0.5
    base = np.floor(texels).astype(int)
    dx, dy = np.moveaxis((texels - base)[..., None], -2, 0)
    x, y = np.moveaxis(base, -1, 0)
    a = level[y % height, x % width]
    b = level[y % height, (x + 1) % width]
    c = level[(y + 1) % height, x % width]
    d = level[(y + 1) % height, (x + 1) % width]
    return (a + dx * (b - a)) * (1.0 - dy) + (c + dx * (d - c)) * dy


def _sample(levels: tuple[np.ndarray, ...], uv: np.ndarray, period: int) -> np.ndarray:
    lod = min(len(levels) - 1, max(0.0, math.log2(max(levels[0].shape[:2]) / period)))
    base = int(lod)
    first = _bilinear(levels[base], uv)
    if lod == base:
        return first
    return first + (lod - base) * (_bilinear(levels[base + 1], uv) - first)


def _patches(uv: np.ndarray, repeat: bool) -> tuple[np.ndarray, np.ndarray]:
    fraction_uv = uv - np.floor(uv)
    if repeat:
        return fraction_uv[None], np.ones((1, *uv.shape[:2], 1))

    # The same barycentric lattice and uint32 translation hash as Grid.
    x, y = np.moveaxis(uv, -1, 0)
    lattice = np.stack((x - y * 0.577350270, y * 1.154700538), axis=-1)
    cell = np.floor(lattice).astype(int)
    fx, fy = np.moveaxis(lattice - cell, -1, 0)
    lower = fx + fy <= 1.0
    offsets = np.array([[[0, 0], [1, 0], [0, 1]], [[1, 1], [0, 1], [1, 0]]])
    triangle = np.logical_not(lower).astype(int)
    vertices = np.moveaxis(cell[..., None, :] + offsets[triangle], -2, 0)
    vx, vy = np.moveaxis((vertices & 0xffff).astype(np.uint32), -1, 0)
    key = (vx * np.uint32(0x9e3779b9)) ^ (vy * np.uint32(0x85ebca6b))
    key = (key ^ (key >> 16)) * np.uint32(0x7feb352d)
    key = (key ^ (key >> 15)) * np.uint32(0x846ca68b)
    key ^= key >> 16
    translation = np.stack((key & 0xffff, key >> 16), axis=-1) / 65536.0
    weights = np.stack((np.where(lower, 1.0 - fx - fy, fx + fy - 1.0),
                        np.where(lower, fx, 1.0 - fx), np.where(lower, fy, 1.0 - fy)))
    return fraction_uv[None] + translation, weights[..., None]


def _unit(vectors: np.ndarray) -> np.ndarray:
    return vectors / np.maximum(np.linalg.norm(vectors, axis=-1, keepdims=True), 1.0e-8)


def _normal(stored: np.ndarray) -> np.ndarray:
    flat = (np.abs(stored - 128 / 255) <= 0.5 / 255).all(axis=-1, keepdims=True)
    xy = 2.0 * stored - 1.0
    xy /= np.maximum(1.0, np.abs(xy).sum(axis=-1, keepdims=True))
    z = np.maximum(0.0, 1.0 - np.abs(xy).sum(axis=-1, keepdims=True))
    return np.where(flat, [0.0, 0.0, 1.0], _unit(np.concatenate((xy, z), axis=-1)))


def _surface(material: Material, maps: dict, period: int, gas: bool) -> tuple:
    appearance = material.appearance
    coordinates = (np.arange(SWATCH_EDGE) + 0.5) / period
    uv = np.stack(np.meshgrid(coordinates, coordinates), axis=-1)
    repeat = appearance.get("texture_sampling") == "repeat"
    patches, weights = _patches(uv, repeat)
    extent = uv.shape[:2]

    roughness = np.full(extent, appearance.get("roughness", 1.0))
    ao = emission_mask = np.ones(extent)
    if "surface" in maps:
        surface = maps["surface"]
        sampled = _sample(surface, patches, period)
        arh = sampled[0]
        if not repeat:
            arh = np.clip(arh + weights[1] * (sampled[1] - arh) + weights[2] * (sampled[2] - arh), 0, 1)
        ao, green, height, emission_mask = np.moveaxis(arh, -1, 0)
        reference_green = surface[-1][0, 0, 1]
        if reference_green > 0:
            roughness = np.clip(roughness * (green / reference_green), 0, 1)
        if appearance.get("alpha_mode") != "blend" and material.representation == "terrain":
            metres = appearance.get("texture_period_m", 1.0)
            cap = min(CELL_SIZE_M / 12, metres / 64)
            depth = (height - 0.5) * min(appearance.get("height_scale_m", 0.0), 2 * cap)
            patches = patches + depth[None, ..., None] * np.array([0.6, 0.8]) / metres

    tint = hex_mean("#" + appearance.get("color_rgba", "FFFFFFFF")) / 255
    base = np.broadcast_to(tint if gas else srgb_to_linear(tint), (*extent, 3))
    if "colour" in maps:
        colour = maps["colour"]
        filtered = (_sample(colour, patches, period)[..., :3] * weights).sum(axis=0)
        if not repeat:
            mean = colour[-1][0, 0, :3]
            variance = np.sqrt(np.square(weights).sum(axis=0))
            filtered = np.clip(mean + (filtered - mean) / variance, 0, 1)
        base = base * filtered

    normal = np.broadcast_to([0.0, 0.0, 1.0], (*extent, 3))
    if "normal" in maps:
        decoded = (_normal(_sample(maps["normal"], patches, period)[..., :2]) * weights).sum(axis=0)
        decoded[..., :2] *= appearance.get("normal_scale", 1.0)
        normal = np.where(np.square(decoded).sum(axis=-1, keepdims=True) > 1.0e-8, _unit(decoded), normal)

    authored = appearance.get("emissive_rgb", [appearance.get(f"emissive_{c}", 0.0) for c in "rgb"])
    emission = 0.0 if gas else np.array(authored) * appearance.get("emissive_strength", 0.0) * emission_mask[..., None]
    return base, normal, roughness, ao, emission


def _light(surface: tuple, appearance: dict, light: str, grayscale: bool) -> Image.Image:
    base, normal, roughness, ao, emission = surface
    direction, ambient, strength = (([0.0, 0.0, 1.0], 0.50, 0.45) if light == "neutral"
                                    else ([-0.75, 0.58, 0.28], 0.12, 0.88))
    direction = _unit(np.asarray(direction))
    halfway = _unit(direction + [0.0, 0.0, 1.0])
    metallic = appearance.get("metallic", 0.0)
    eta = appearance.get("ior", 1.5)
    dielectric = ((eta - 1) / (eta + 1)) ** 2
    f0 = dielectric * (1 - metallic) + base * metallic
    diffuse = (ambient + strength * np.clip(normal @ direction, 0, 1)) * ao
    specular = np.clip(normal @ halfway, 0, 1) ** (2.0 + 46.0 * np.square(1.0 - roughness))
    linear = (base * (1.0 - f0) * (1.0 - metallic) * diffuse[..., None]
              + f0 * (0.10 + 0.30 * strength * specular[..., None]) + emission)
    if grayscale:
        linear = np.repeat(gray(np.clip(linear, 0, 1))[..., None], 3, axis=-1)
    return Image.fromarray(np.rint(linear_to_srgb(linear) * 255).astype(np.uint8))


def render(paths: ForgePaths, catalogue: Catalogue, *, assets: list[str], cooked: Path | None, blind: bool) -> int:
    _scratch_destination(paths)
    stems = catalogue.colour_stems()
    assets = list(dict.fromkeys(assets))

    @lru_cache(maxsize=None)
    def load(path: Path, role: str) -> tuple:
        content = path.read_bytes()
        return _decode(content, role), hashlib.sha256(content).hexdigest()

    rows = [(period, light, grayscale) for period in PERIOD_PIXELS
            for light in LIGHTS for grayscale in (False, True)]
    sheet = Image.new("RGB", (LABEL_WIDTH + len(assets) * ROW_HEIGHT,
                             HEADER_HEIGHT + len(rows) * ROW_HEIGHT), (26, 28, 30))
    draw = ImageDraw.Draw(sheet)
    font = _font(12)
    for row, (period, light, grayscale) in enumerate(rows):
        y = HEADER_HEIGHT + row * ROW_HEIGHT
        draw.text((6, y + 38), f"{period} px / period", font=font, fill="white")
        draw.text((6, y + 55), f"{light} {'gray' if grayscale else 'colour'}", font=font, fill="white")

    summary = {}
    for column, ident in enumerate(assets):
        material = catalogue.material(ident)
        maps, signatures = {}, {}
        for field, role in SLOTS:
            binding = _binding(catalogue, material, field, role)
            if binding is None:
                continue
            path = (paths.pack_root / _read_toml(binding.descriptor_path)["source"] if cooked is None
                    else cooked / "textures" / binding.source_basename)
            maps[role], signatures[role] = load(path, role)

        x = LABEL_WIDTH + column * ROW_HEIGHT
        label = f"{column + 1:02d}" if blind else material.appearance.get("display_name", ident)
        draw.text((x + 2, 8), label, font=font, fill="white")
        surfaces = {period: _surface(material, maps, period, stems.get(ident) in GASES) for period in PERIOD_PIXELS}
        summary[ident] = {
            "descriptor_sha256": hashlib.sha256(material.path.read_bytes()).hexdigest(), "dds_sha256": signatures,
            "roughness_p50": {str(period): round(float(np.median(values[2])), 6)
                              for period, values in surfaces.items()},
        }
        for row, (period, light, grayscale) in enumerate(rows):
            picture = _light(surfaces[period], material.appearance, light, grayscale)
            sheet.paste(picture, (x, HEADER_HEIGHT + row * ROW_HEIGHT))

    paths.output_root.mkdir(parents=True, exist_ok=True)
    sheet.save(paths.output_root / "play-scale.png")
    result = {"period_pixels": PERIOD_PIXELS, "lights": LIGHTS, "blind": blind,
              "materials": summary}
    (paths.output_root / "play-scale.json").write_text(json.dumps(result, indent=2) + "\n", encoding="utf-8")
    print(f"compare: play-scale swatches for {len(assets)} materials -> {paths.output_root}")
    return 0
