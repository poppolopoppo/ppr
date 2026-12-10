"""Normalize the pinned Blender export into the six Forge material inputs."""

import hashlib
import io
import os
from pathlib import Path

import cv2
import numpy as np
from PIL import Image

from ..run import _write_png


ROLES = ("albedo", "normal", "ao", "roughness", "height", "emissive")
_RGB = {"albedo", "normal", "emissive"}
_SRGB = {"albedo", "emissive"}
_SUFFIXES = {
    "albedo": ("albedo.png",),
    "normal": ("normal.png",),
    "ao": ("occlusion.exr", "occlusion.png"),
    "roughness": ("rough.exr", "rough.png"),
    "height": ("displace.exr", "displace.png"),
    "emissive": ("emission.png", "emission.exr"),
}


def _pixels(content, role, size, location):
    expected_mode = "RGB" if role in _RGB else "L"
    if Path(location).suffix == ".exr":
        os.environ.setdefault("OPENCV_IO_ENABLE_OPENEXR", "1")
        pixels = cv2.imdecode(np.frombuffer(content, dtype=np.uint8), cv2.IMREAD_UNCHANGED)
        if pixels is None or pixels.shape[:2] != (size, size) or not np.isfinite(pixels).all():
            raise ValueError(f"{location}: invalid {size}×{size} Material Maker EXR")
        if pixels.ndim == 3:
            pixels = pixels[..., :3][..., ::-1] if expected_mode == "RGB" else pixels[..., 0]
        if pixels.ndim != (3 if expected_mode == "RGB" else 2):
            raise ValueError(f"{location}: unexpected EXR channels for {role}")
        return (np.clip(pixels, 0, 1) * 255).astype(np.uint8)

    with Image.open(io.BytesIO(content)) as image:
        modes = ("RGB", "RGBA") if expected_mode == "RGB" else ("L", "RGB", "RGBA")
        if (image.format != "PNG" or image.n_frames != 1 or image.mode not in modes
                or content[24] != 8 or image.size != (size, size)):
            raise ValueError(f"{location}: expected a {size}×{size} 8-bit {expected_mode} PNG")
        if expected_mode == "L" and image.mode != "L":
            red, green, blue = (image.getchannel(channel).tobytes() for channel in "RGB")
            if red != green or red != blue:
                raise ValueError(f"{location}: {role} must be grayscale")
        return np.asarray(image.convert(expected_mode))


def _grade(pixels, color):
    hue, saturation, value = color
    hsv = cv2.cvtColor(pixels, cv2.COLOR_RGB2HSV).astype(np.float32)
    hsv[..., 0] = (hsv[..., 0] + hue * 179) % 180
    hsv[..., 1] = np.clip(hsv[..., 1] * saturation, 0, 255)
    hsv[..., 2] = np.clip(hsv[..., 2] * value, 0, 255)
    return cv2.cvtColor(np.rint(hsv).astype(np.uint8), cv2.COLOR_HSV2RGB)


def _grade_albedo(pixels, recipe):
    mode = recipe.get("color_mode")
    if mode == "cloud":
        gray = cv2.cvtColor(pixels, cv2.COLOR_RGB2GRAY).astype(np.float32) / 255
        blur = recipe["cloud_blur"]
        if blur > 0:
            radius = max(1, int(np.ceil(blur * 3)))
            offsets = np.arange(-radius, radius + 1, dtype=np.float32)
            kernel = np.exp(-(offsets * offsets) / (2 * blur * blur))
            kernel /= kernel.sum()
            for axis in (1, 0):
                filtered = np.zeros_like(gray)
                for offset, weight in zip(offsets.astype(np.int32), kernel):
                    filtered += weight * np.roll(gray, offset, axis=axis)
                gray = filtered
        spread = max(float(gray.std()), 1e-3)
        gray = np.clip((gray - float(gray.mean())) / spread * recipe["cloud_contrast"] + 0.55, 0, 1)
        color = np.asarray(recipe["cloud_color"], dtype=np.float32)
        output = (0.55 + 0.75 * gray[..., None]) * color
        return np.clip(np.rint(output * 255), 0, 255).astype(np.uint8)
    if mode is not None:
        raise ValueError(f"unsupported Material Maker color mode {mode!r}")
    return _grade(pixels, recipe["color"]) if recipe.get("color") else pixels


def _unit_normals(values):
    return values / np.maximum(np.linalg.norm(values, axis=-1, keepdims=True), 1e-6)


def _normal_rgb(pixels):
    normal = _unit_normals(pixels.astype(np.float32) / 255 * 2 - 1)
    return np.clip(np.rint((normal * 0.5 + 0.5) * 255), 0, 255).astype(np.uint8)


def _blend(role, base, donor, alpha):
    if base is None:
        return donor
    if role in _RGB and isinstance(alpha, np.ndarray):
        alpha = alpha[..., None]
    if role == "normal":
        a = base.astype(np.float32) / 127.5 - 1
        b = donor.astype(np.float32) / 127.5 - 1
        normal = _unit_normals(a * (1 - alpha) + b * alpha)
        return np.clip(np.rint((normal * 0.5 + 0.5) * 255), 0, 255).astype(np.uint8)
    return np.clip(base.astype(np.float32) * (1 - alpha) + donor.astype(np.float32) * alpha, 0, 255).astype(np.uint8)


class BlenderMaps:
    def __init__(self, raw, graphs, size):
        self.raw = raw
        self.graphs = graphs
        self.size = size
        self._pixels = {}
        self.files = {}

    def get(self, source, role):
        graph_id = str(source)
        key = (graph_id, role)
        if key not in self._pixels:
            directory = self.raw / graph_id
            stem = self.graphs[graph_id].stem
            found = [directory / f"{stem}_{suffix}" for suffix in _SUFFIXES[role]
                     if (directory / f"{stem}_{suffix}").is_file()]
            if len(found) > 1:
                raise ValueError(f"graph {graph_id}/{role}: ambiguous Blender outputs")
            self._pixels[key] = None
            if found:
                path = found[0]
                content = path.read_bytes()
                self._pixels[key] = _pixels(content, role, self.size, str(path))
                self.files.setdefault(graph_id, {})[role] = {
                    "filename": path.name, "sha256": hashlib.sha256(content).hexdigest(),
                }
        return self._pixels[key]

    def require(self, source, role):
        pixels = self.get(source, role)
        if pixels is None:
            raise ValueError(f"graph {source}: missing required {role} export")
        return pixels


def _layer_alpha(maps, mask):
    pixels = maps.require(mask["source_id"], mask["channel"])
    if pixels.ndim == 3:
        pixels = cv2.cvtColor(pixels, cv2.COLOR_RGB2GRAY) if mask["channel"] == "albedo" else pixels.max(axis=-1)
    values = pixels.astype(np.float32) / 255
    low, high = mask["low"], mask["high"]
    if low >= high:
        raise ValueError("Material Maker layer transition must have low < high")
    t = np.clip((values - low) / (high - low), 0, 1)
    alpha = t * t * (3 - 2 * t)
    return 1 - alpha if mask.get("invert") else alpha


def normalize(name, recipe, locked, rendered, read_locked, destination, spatial, omitted_donors):
    forced = set(recipe.get("force_fallback", []))
    retained = set(locked["fallback_channels"])
    primary = str(recipe["source_id"])
    blended = ([recipe["blend"]] if "blend" in recipe else []) + recipe.get("blends", [])
    layers = recipe.get("layers", [])
    records = {}
    for role in ROLES:
        inputs = []
        if role in retained:
            entry = locked["maps"][role]
            pixels = _pixels(read_locked(entry), role, rendered.size, entry["path"])
            origin = "neutral" if role == "emissive" and not pixels.any() else "authored"
            transform = "retained sealed reference plane"
            inputs.append(entry)
        else:
            pixels = None if role in forced else rendered.get(primary, role)
            if pixels is not None:
                inputs.append({"graph": primary, "role": role})
            for index, layer in enumerate((*blended, *layers)):
                if role not in layer["weights"]:
                    continue
                donor_id = str(layer["source_id"])
                if role in omitted_donors.get(donor_id, ()):
                    continue
                donor = rendered.require(donor_id, role)
                weight = layer["weights"][role]
                if role == "normal":
                    donor = _normal_rgb(donor)
                    if pixels is not None and index < len(blended):
                        pixels = _normal_rgb(pixels)
                if role == "albedo" and layer.get("color"):
                    donor = _grade(donor, layer["color"])
                if "mask" in layer:
                    weight = weight * _layer_alpha(rendered, layer["mask"])
                    inputs.append({"graph": str(layer["mask"]["source_id"]), "role": layer["mask"]["channel"]})
                inputs.append({"graph": donor_id, "role": role})
                pixels = _blend(role, pixels, donor, weight)
            if pixels is None:
                raise ValueError(f"{name}/{role}: no required map in selected graphs or sealed recipe")

            origin = "derived" if len(inputs) > 1 else "graph"
            transform = "layered Blender export" if len(inputs) > 1 else "Blender export"
            if role == "albedo" and (recipe.get("color") or recipe.get("color_mode")):
                pixels = _grade_albedo(pixels, recipe)
                origin = "derived"
                transform += ", color grade"
            if role == "normal":
                pixels = _normal_rgb(pixels)
            if role == "roughness":
                pixels = np.clip(pixels.astype(np.float32) * 0.9 + 12.75, 12, 243).astype(np.uint8)
                origin = "derived"
                transform += ", reference roughness range"

        if role == "emissive" and spatial and not pixels.any():
            raise ValueError(f"{name}: spatial emission needs a nonzero mask")
        relative = f"materials/{name}/{role}.png"
        path = destination / relative
        _write_png(path, pixels, srgb=role in _SRGB)
        records[role] = {
            "path": relative, "sha256": hashlib.sha256(path.read_bytes()).hexdigest(),
            "origin": origin, "transform": transform, "inputs": inputs,
            "size": [rendered.size, rendered.size], "color_space": "srgb" if role in _SRGB else "linear",
        }
    return records
