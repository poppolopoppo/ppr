#!/usr/bin/env python3
"""Normalize exported community maps into the PPR swap-contract layout."""

from __future__ import annotations

import argparse
import json
import shutil
import sys
import tomllib
from pathlib import Path

import cv2
import numpy as np

ROOT = Path(__file__).resolve().parents[2]
sys.path.insert(0, str(ROOT / "kb" / "tools"))
from stylized_materials import ao_from_height, fbm, normal_from_height, save_linear, save_srgb, wrap_blur  # noqa: E402

SIZE = 256


def load_png(path: Path) -> np.ndarray | None:
    image = cv2.imread(str(path), cv2.IMREAD_UNCHANGED)
    if image is None:
        return None
    if image.ndim == 2:
        image = np.stack([image] * 3, axis=-1)
    if image.shape[2] == 4:
        image = image[..., :3]
    image = cv2.cvtColor(image, cv2.COLOR_BGR2RGB)
    if image.dtype != np.uint8:
        image = np.clip(image * 255.0, 0, 255).astype(np.uint8) if image.dtype.kind == "f" else image.astype(np.uint8)
    return image


def load_scalar(path: Path) -> np.ndarray | None:
    image = cv2.imread(str(path), cv2.IMREAD_UNCHANGED)
    if image is None:
        return None
    if image.ndim == 3:
        image = image[..., 0]
    if image.dtype != np.uint8:
        image = np.clip(image * 255.0, 0, 255).astype(np.uint8) if image.dtype.kind == "f" else image.astype(np.uint8)
    return image


def resize_rgb(image: np.ndarray, size: int = SIZE) -> np.ndarray:
    if image.shape[:2] == (size, size):
        return image
    return cv2.resize(image, (size, size), interpolation=cv2.INTER_AREA)


def resize_scalar(image: np.ndarray, size: int = SIZE) -> np.ndarray:
    if image.shape[:2] == (size, size):
        return image
    return cv2.resize(image, (size, size), interpolation=cv2.INTER_AREA)


def resize_normal(image: np.ndarray, size: int = SIZE) -> np.ndarray:
    rgb = image.astype(np.float32) / 255.0
    xyz = rgb * 2.0 - 1.0
    xyz = cv2.resize(xyz, (size, size), interpolation=cv2.INTER_AREA)
    length = np.linalg.norm(xyz, axis=-1, keepdims=True)
    xyz = xyz / np.maximum(length, 1e-6)
    return np.clip(np.rint((xyz * 0.5 + 0.5) * 255.0), 0, 255).astype(np.uint8)


def blend_rgb(primary: np.ndarray, secondary: np.ndarray, weight: float) -> np.ndarray:
    return np.clip(primary.astype(np.float32) * (1.0 - weight) + secondary.astype(np.float32) * weight, 0, 255).astype(np.uint8)


def blend_scalar(primary: np.ndarray, secondary: np.ndarray, weight: float) -> np.ndarray:
    return blend_rgb(primary, secondary, weight)


def blend_normal(primary: np.ndarray, secondary: np.ndarray, weight: float) -> np.ndarray:
    a = primary.astype(np.float32) / 127.5 - 1.0
    b = secondary.astype(np.float32) / 127.5 - 1.0
    mixed = a * (1.0 - weight) + b * weight
    mixed /= np.maximum(np.linalg.norm(mixed, axis=-1, keepdims=True), 1e-6)
    return np.clip(np.rint((mixed * 0.5 + 0.5) * 255.0), 0, 255).astype(np.uint8)


def find(directory: Path, stem: str, suffixes: list[str]) -> Path | None:
    for suffix in suffixes:
        path = directory / (f"{stem}{suffix}" if suffix.startswith("_") else suffix)
        if path.is_file() and path.stat().st_size:
            return path
    return None


CHANNEL_SPECS = {
    "albedo": (["_albedo.png", "_alb.png", "albedo.png"], "rgb"),
    "normal": (["_normal.png", "_nrm.png", "_norm.png", "normal.png"], "normal"),
    "roughness": (["_rough.exr", "_roughness.exr", "_rough.png", "_rgh.png", "roughness.png"], "scalar"),
    "height": (["_displace.exr", "_height.exr", "_disp.png", "_height.png", "height.png"], "scalar"),
    "ao": (["_occlusion.exr", "_ao.exr", "_occl.png", "_occlusion.png", "occlusion.png", "_ao.png"], "scalar"),
    "metallic": (["_metal.exr", "_metallic.exr", "_metal.png", "_met.png", "metal.png"], "scalar"),
    "emissive": (["_emission.png", "_emissive.png", "_emission.exr", "_emit.png", "emission.png"], "rgb"),
}


def load_layer(source_id: str, candidates: Path) -> dict[str, np.ndarray | None]:
    directory = candidates / source_id
    output = {}
    for channel, (suffixes, kind) in CHANNEL_SPECS.items():
        path = find(directory, source_id, suffixes)
        if path is None:
            output[channel] = None
        elif kind == "rgb":
            image = load_png(path)
            output[channel] = resize_rgb(image) if image is not None else None
        elif kind == "normal":
            image = load_png(path)
            output[channel] = resize_normal(image) if image is not None else None
        else:
            image = load_scalar(path)
            output[channel] = resize_scalar(image) if image is not None else None
    return output


def mask_from_source(spec: dict, candidates: Path, cache: dict[str, dict]) -> np.ndarray:
    source_id = str(spec["source_id"])
    if source_id not in cache:
        cache[source_id] = load_layer(source_id, candidates)
    maps = cache[source_id]
    channel = spec.get("channel", "height")
    image = maps.get(channel)
    if image is None:
        return np.ones((SIZE, SIZE), np.float32)
    if channel == "albedo":
        value = cv2.cvtColor(image, cv2.COLOR_RGB2GRAY).astype(np.float32) / 255.0
    elif channel == "emissive":
        value = image.max(axis=-1).astype(np.float32) / 255.0
    else:
        value = image.astype(np.float32) / 255.0
    low = float(spec.get("low", 0.35))
    high = float(spec.get("high", 0.65))
    if high <= low:
        mask = (value >= low).astype(np.float32)
    else:
        t = np.clip((value - low) / (high - low), 0.0, 1.0)
        mask = (t * t * (3.0 - 2.0 * t)).astype(np.float32)
    if spec.get("invert"):
        mask = 1.0 - mask
    return mask


def blend_rgb_mask(primary: np.ndarray, secondary: np.ndarray, alpha: np.ndarray) -> np.ndarray:
    weight = alpha[..., None]
    mixed = primary.astype(np.float32) * (1.0 - weight) + secondary.astype(np.float32) * weight
    return np.clip(mixed, 0, 255).astype(np.uint8)


def blend_scalar_mask(primary: np.ndarray, secondary: np.ndarray, alpha: np.ndarray) -> np.ndarray:
    mixed = primary.astype(np.float32) * (1.0 - alpha) + secondary.astype(np.float32) * alpha
    return np.clip(mixed, 0, 255).astype(np.uint8)


def blend_normal_mask(primary: np.ndarray, secondary: np.ndarray, alpha: np.ndarray) -> np.ndarray:
    a = primary.astype(np.float32) / 127.5 - 1.0
    b = secondary.astype(np.float32) / 127.5 - 1.0
    weight = alpha[..., None]
    mixed = a * (1.0 - weight) + b * weight
    mixed /= np.maximum(np.linalg.norm(mixed, axis=-1, keepdims=True), 1e-6)
    return np.clip(np.rint((mixed * 0.5 + 0.5) * 255.0), 0, 255).astype(np.uint8)


def apply_layer(current: dict[str, np.ndarray | None], layer: dict, candidates: Path,
                cache: dict[str, dict]) -> dict[str, np.ndarray | None]:
    source_id = str(layer["source_id"])
    if source_id not in cache:
        cache[source_id] = load_layer(source_id, candidates)
    maps = cache[source_id]
    mask = mask_from_source(layer["mask"], candidates, cache) if layer.get("mask") else np.ones((SIZE, SIZE), np.float32)
    for channel, weight in layer.get("weights", {}).items():
        other = maps.get(channel)
        if other is None:
            continue
        if channel == "albedo" and layer.get("color"):
            other = adjust_albedo(other, layer["color"])
        base = current.get(channel)
        if base is None:
            current[channel] = other
            continue
        alpha = mask * float(weight)
        if channel == "normal":
            current[channel] = blend_normal_mask(base, other, alpha)
        elif channel in ("albedo", "emissive"):
            current[channel] = blend_rgb_mask(base, other, alpha)
        else:
            current[channel] = blend_scalar_mask(base, other, alpha)
    return current


def rust_albedo(image: np.ndarray) -> np.ndarray:
    """Map luminance to an oxide ramp while keeping the source relief/pattern."""
    gray = cv2.cvtColor(image, cv2.COLOR_RGB2GRAY).astype(np.float32) / 255.0
    stops = [0.0, 0.25, 0.5, 0.72, 0.9, 1.0]
    colors = np.array([
        [0.10, 0.035, 0.015], [0.32, 0.09, 0.025], [0.58, 0.16, 0.04],
        [0.78, 0.30, 0.07], [0.92, 0.50, 0.14], [0.98, 0.72, 0.36],
    ], np.float32)
    output = np.empty_like(image, np.float32)
    for channel in range(3):
        output[..., channel] = np.interp(gray, stops, colors[:, channel])
    return np.clip(np.rint(output * 255.0), 0, 255).astype(np.uint8)


def gem_albedo(image: np.ndarray, color: list[float], contrast: float = 1.0) -> np.ndarray:
    """Colourise a grayscale gem render while keeping bright facet highlights.

    contrast < 1 compresses the luminance range around its mean, which knocks
    back bright linear features (threads, veins) that would otherwise dominate
    the colourised structure."""
    gray = cv2.cvtColor(image, cv2.COLOR_RGB2GRAY).astype(np.float32) / 255.0
    if contrast != 1.0:
        mean = float(gray.mean())
        gray = np.clip((gray - mean) * contrast + mean, 0.0, 1.0)
    base = np.array(color, np.float32)
    output = base[None, None, :] * (0.25 + 0.90 * gray[..., None]) + (gray[..., None] ** 3) * 0.35
    return np.clip(np.rint(output * 255.0), 0, 255).astype(np.uint8)


def cloud_albedo(image: np.ndarray, color: list[float], blur: float = 0.0,
                 contrast: float = 0.18) -> np.ndarray:
    """Turn a surface albedo into a soft tinted haze for particle gases."""
    gray = cv2.cvtColor(image, cv2.COLOR_RGB2GRAY).astype(np.float32) / 255.0
    if blur > 0.0:
        gray = wrap_blur(gray, float(blur))
    spread = max(float(gray.std()), 1e-3)
    gray = np.clip((gray - float(gray.mean())) / spread * float(contrast) + 0.55, 0.0, 1.0)
    base = np.array(color, np.float32)
    output = base[None, None, :] * (0.55 + 0.75 * gray[..., None])
    return np.clip(np.rint(output * 255.0), 0, 255).astype(np.uint8)


def adjust_albedo(image: np.ndarray, color: list[float] | None) -> np.ndarray:
    if not color:
        return image
    hue, saturation, value = (float(item) for item in color)
    hsv = cv2.cvtColor(image, cv2.COLOR_RGB2HSV).astype(np.float32)
    hsv[..., 0] = np.mod(hsv[..., 0] + hue * 179.0, 180.0)
    hsv[..., 1] = np.clip(hsv[..., 1] * saturation, 0, 255)
    hsv[..., 2] = np.clip(hsv[..., 2] * value, 0, 255)
    return cv2.cvtColor(np.rint(hsv).astype(np.uint8), cv2.COLOR_HSV2RGB)


# The deterministic renderer's map sets are legacy provenance for the original
# launch materials only. Retaken and newly ported materials must derive missing
# channels from their community maps; otherwise an old authored normal/AO can
# silently pair with a new community albedo/height.
FALLBACK_IDS = {
    "sandstone", "limestone", "shale", "chalk", "basalt", "bedrock", "granite",
    "pumice", "obsidian", "copper_ore", "iron", "sulfur", "crystal", "ice",
    "dirt", "algae", "slime", "water", "masonry", "glass", "uranium_ore",
}


def fallback(ppr_id: str, channel: str) -> Path:
    if ppr_id not in FALLBACK_IDS:
        return ROOT / "kb" / "generated" / "__no_fallback__" / f"{ppr_id}_{channel}.png"
    return ROOT / "kb" / "generated" / ppr_id / f"{ppr_id}_{channel}.png"


def descriptor(ppr_id: str) -> dict:
    path = ROOT / "assets" / "worldgen" / "default" / "materials" / f"asset-material_{ppr_id}.toml"
    if not path.is_file():
        return {}
    return tomllib.load(path.open("rb"))


CHANNELS = ["albedo", "normal", "roughness", "height", "ao", "metallic",
            "emissive", "transmittance", "absorption"]


def import_procedural(ppr_id: str, entry: dict, target: Path) -> dict:
    source = ROOT / "kb" / "generated" / ppr_id
    missing = [channel for channel in CHANNELS if not (source / f"{ppr_id}_{channel}.png").is_file()]
    if missing:
        raise RuntimeError(f"{ppr_id}: missing authored channels {missing}")
    for channel in CHANNELS:
        shutil.copy2(source / f"{ppr_id}_{channel}.png", target / f"{ppr_id}_{channel}.png")

    prior_path = source / "material.json"
    prior = json.loads(prior_path.read_text()) if prior_path.is_file() else {}
    doc = descriptor(ppr_id)
    appearance = doc.get("appearance", {})
    record = {
        "id": ppr_id,
        "source_id": "authored",
        "source_title": "PPR authored",
        "source_author": "PPR",
        "source_license": "Original",
        "family": entry.get("family"),
        "recipe_cards": entry.get("cards", []),
        "fallback_channels": [],
        "rendered_by": "ppr-authored",
        "notes": entry.get("notes", ""),
        "representation": doc.get("representation", prior.get("representation", "terrain")),
        "seed": entry.get("seed"),
        "seed_applied": False,
        "graph_seed": entry.get("seed"),
        "emissive": prior.get("emissive", [0.0, 0.0, 0.0]),
        "emissive_strength": float(prior.get("emissive_strength", appearance.get("emissive_strength", 0.0))),
        "metallic": float(prior.get("metallic", appearance.get("metallic", 0.0))),
        "transmission": float(prior.get("transmission", 1.0)),
        "absorption": float(prior.get("absorption", 0.0)),
    }
    graph = source / f"{ppr_id}.ptex"
    if graph.is_file():
        shutil.copy2(graph, target / f"{ppr_id}.ptex")
    (target / "material.json").write_text(json.dumps(record, indent=2) + "\n")
    return record


def main() -> int:
    parser = argparse.ArgumentParser()
    parser.add_argument("--mapping", type=Path, default=ROOT / "kb" / "community-map.json")
    parser.add_argument("--candidates", type=Path, default=Path("/tmp/opencode/mm_candidates"))
    parser.add_argument("--out", type=Path, default=ROOT / "kb" / "community-generated")
    args = parser.parse_args()

    mapping = json.loads(args.mapping.read_text())
    manifest = json.loads((ROOT / "kb" / "manifest.json").read_text())
    meta = {str(item["id"]): item for item in manifest["materials"]}
    args.out.mkdir(parents=True, exist_ok=True)
    report = []
    credits = []

    for ppr_id, entry in mapping["materials"].items():
        source_id = str(entry["source_id"])
        source_dir = args.candidates / source_id
        target = args.out / ppr_id
        target.mkdir(parents=True, exist_ok=True)
        missing = []

        if entry.get("procedural"):
            record = import_procedural(ppr_id, entry, target)
            report.append(record)
            credits.append({"ppr_id": ppr_id, "source_id": "authored", "title": "PPR authored",
                            "author": "PPR", "license": "Original"})
            print(f"{ppr_id:14s} <- authored {record['notes']}")
            continue

        prior_path = ROOT / "kb" / "generated" / ppr_id / "material.json"
        prior = json.loads(prior_path.read_text()) if prior_path.is_file() else {}
        doc = descriptor(ppr_id)
        appearance = doc.get("appearance", {})
        rough_ref = float(appearance.get("roughness", 0.8))
        metallic_ref = float(appearance.get("metallic", 0.0))
        emissive_strength = float(prior.get("emissive_strength", appearance.get("emissive_strength", 0.0)))

        albedo_path = find(source_dir, source_id, ["_albedo.png", "_alb.png", "albedo.png"])
        normal_path = find(source_dir, source_id, ["_normal.png", "_nrm.png", "_norm.png", "normal.png"])
        rough_path = find(source_dir, source_id, ["_rough.exr", "_roughness.exr", "_rough.png", "_rgh.png", "roughness.png"])
        height_path = find(source_dir, source_id, ["_displace.exr", "_height.exr", "_disp.png", "_height.png", "height.png"])
        ao_path = find(source_dir, source_id, ["_occlusion.exr", "_ao.exr", "_occl.png", "_occlusion.png", "occlusion.png", "_ao.png"])
        metal_path = find(source_dir, source_id, ["_metal.exr", "_metallic.exr", "_metal.png", "_met.png", "metal.png"])
        emission_path = find(source_dir, source_id, ["_emission.png", "_emissive.png", "_emission.exr", "_emit.png", "emission.png"])

        forced = set(entry.get("force_fallback", []))
        albedo = None if "albedo" in forced else (load_png(albedo_path) if albedo_path else None)
        albedo_from_source = albedo is not None
        normal = None if "normal" in forced else (load_png(normal_path) if normal_path else None)
        rough = None if "roughness" in forced else (load_scalar(rough_path) if rough_path else None)
        height = None if "height" in forced else (load_scalar(height_path) if height_path else None)
        ao = None if "ao" in forced else (load_scalar(ao_path) if ao_path else None)
        metal = None if "metallic" in forced else (load_scalar(metal_path) if metal_path else None)
        emission = None if "emissive" in forced else (load_png(emission_path) if emission_path else None)

        blend_specs = []
        if entry.get("blend"):
            blend_specs.append(entry["blend"])
        blend_specs.extend(entry.get("blends", []))
        for blend_spec in blend_specs:
            secondary_id = str(blend_spec["source_id"])
            secondary_dir = args.candidates / secondary_id
            weights = blend_spec.get("weights", {})
            def sec(suffixes):
                p = find(secondary_dir, secondary_id, suffixes)
                return p
            specs = {
                "albedo": (["_albedo.png", "_alb.png", "albedo.png"], "rgb"),
                "normal": (["_normal.png", "_nrm.png", "_norm.png", "normal.png"], "normal"),
                "roughness": (["_rough.exr", "_roughness.exr", "_rough.png", "_rgh.png", "roughness.png"], "scalar"),
                "height": (["_displace.exr", "_height.exr", "_disp.png", "_height.png", "height.png"], "scalar"),
                "ao": (["_occlusion.exr", "_ao.exr", "_occl.png", "_occlusion.png", "occlusion.png", "_ao.png"], "scalar"),
                "metallic": (["_metal.exr", "_metallic.exr", "_metal.png", "_met.png", "metal.png"], "scalar"),
                "emissive": (["_emission.png", "_emissive.png", "_emission.exr", "_emit.png", "emission.png"], "rgb"),
            }
            current = {"albedo": albedo, "normal": normal, "roughness": rough, "height": height,
                       "ao": ao, "metallic": metal, "emissive": emission}
            for channel, weight in weights.items():
                if channel not in specs:
                    continue
                path = sec(specs[channel][0])
                if path is None:
                    continue
                if specs[channel][1] == "rgb":
                    other = load_png(path)
                    if other is not None:
                        other = resize_rgb(other)
                        current[channel] = other if current[channel] is None else blend_rgb(resize_rgb(current[channel]), other, float(weight))
                elif specs[channel][1] == "normal":
                    other = load_png(path)
                    if other is not None:
                        current[channel] = resize_normal(other) if current[channel] is None else blend_normal(resize_normal(current[channel]), resize_normal(other), float(weight))
                else:
                    other = load_scalar(path)
                    if other is not None:
                        current[channel] = resize_scalar(other) if current[channel] is None else blend_scalar(resize_scalar(current[channel]), resize_scalar(other), float(weight))
            albedo, normal, rough, height, ao, metal, emission = (
                current["albedo"], current["normal"], current["roughness"], current["height"],
                current["ao"], current["metallic"], current["emissive"])

        layer_specs = entry.get("layers", [])
        if layer_specs:
            current = {"albedo": albedo, "normal": normal, "roughness": rough, "height": height,
                       "ao": ao, "metallic": metal, "emissive": emission}
            cache = {}
            for layer in layer_specs:
                current = apply_layer(current, layer, args.candidates, cache)
            if entry.get("metallic_from_mask"):
                mask = mask_from_source(entry["metallic_from_mask"], args.candidates, cache)
                current["metallic"] = np.rint(mask * 255.0).astype(np.uint8)
            albedo, normal, rough, height, ao, metal, emission = (
                current["albedo"], current["normal"], current["roughness"], current["height"],
                current["ao"], current["metallic"], current["emissive"])

        # A graph may write an empty placeholder or a completely flat map. Keep a
        # flat map when the target has no authored fallback to replace it.
        if albedo is not None and float(albedo.std()) < 4.0 and fallback(ppr_id, "albedo").is_file():
            albedo = None
        if normal is not None and float(normal.std()) < 2.0:
            normal = None
        if rough is not None and float(rough.std()) < 2.0:
            rough = None
        if height is not None and float(height.std()) < 2.0:
            height = None
        if ao is not None and float(ao.std()) < 2.0 and float(ao.mean()) > 250.0:
            ao = None

        fallback_used = []
        if albedo is None:
            albedo = load_png(fallback(ppr_id, "albedo")); fallback_used.append("albedo")
        if normal is None:
            normal = load_png(fallback(ppr_id, "normal")); fallback_used.append("normal")
        if rough is None:
            rough = load_scalar(fallback(ppr_id, "roughness")); fallback_used.append("roughness")
        if height is None:
            height = load_scalar(fallback(ppr_id, "height")); fallback_used.append("height")
        if ao is None:
            ao = load_scalar(fallback(ppr_id, "ao")); fallback_used.append("ao")
        if metal is None:
            metal = load_scalar(fallback(ppr_id, "metallic")); fallback_used.append("metallic")
        if emission is None:
            emission = load_png(fallback(ppr_id, "emissive")); fallback_used.append("emissive")

        # Required remaining maps are small optical masks; reuse the authored
        # fallback values unless the community graph supplied them.
        trans = load_scalar(fallback(ppr_id, "transmittance"))
        absorb = load_scalar(fallback(ppr_id, "absorption"))
        if trans is None:
            trans = np.full((SIZE, SIZE), 255, np.uint8)
        if absorb is None:
            absorb = np.zeros((SIZE, SIZE), np.uint8)

        # New material targets may have no prior fallback. Derive the missing
        # channels from the source albedo and the authored descriptor.
        if albedo is None:
            raise RuntimeError(f"{ppr_id}: no albedo source")
        albedo = resize_rgb(albedo)
        if albedo_from_source:
            if entry.get("color_mode") == "rust":
                albedo = rust_albedo(albedo)
            elif entry.get("color_mode") == "gem":
                albedo = gem_albedo(albedo, entry.get("gem_color", [0.85, 0.03, 0.10]),
                                    float(entry.get("gem_contrast", 1.0)))
            elif entry.get("color_mode") == "cloud":
                albedo = cloud_albedo(albedo, entry.get("cloud_color", [0.8, 0.8, 0.8]),
                                      float(entry.get("cloud_blur", 0.0)),
                                      float(entry.get("cloud_contrast", 0.18)))
            else:
                albedo = adjust_albedo(albedo, entry.get("color"))
        if entry.get("grain"):
            amount = float(entry["grain"])
            grain = fbm(SIZE, 28, 28, octaves=3, seed=sum(ord(c) for c in ppr_id))
            albedo = np.clip(albedo.astype(np.float32) * (1.0 - amount * 0.5 + amount * grain[..., None]), 0, 255).astype(np.uint8)
        if height is None:
            gray = cv2.cvtColor(resize_rgb(albedo), cv2.COLOR_RGB2GRAY).astype(np.float32) / 255.0
            height = np.clip(wrap_blur(gray, 2.0), 0, 1)
            height = np.rint(height * 255).astype(np.uint8)
            spread = float(height.std())
            if spread < 20.0:
                height = np.clip(128.0 + (height.astype(np.float32) - float(height.mean())) * (30.0 / max(spread, 1.0)), 0, 255)
                height = np.rint(height).astype(np.uint8)
        if normal is None:
            normal = normal_from_height(height.astype(np.float32) / 255.0, 4.0)
            normal = (normal * 255).astype(np.uint8)
        if ao is None:
            ao = ao_from_height(height.astype(np.float32) / 255.0, 0.55)
            ao = np.rint(ao * 255).astype(np.uint8)
        if rough is None:
            h = height.astype(np.float32) / 255.0
            spread = max(float(h.std()), 1e-4)
            delta = (h - float(h.mean())) / spread * 0.035
            rough = np.clip(min(rough_ref, 0.88) + delta, 0.08, 0.95)
            rough = np.rint(rough * 255).astype(np.uint8)
        if metal is None:
            metal = np.full((SIZE, SIZE), int(np.clip(metallic_ref, 0, 1) * 255), np.uint8)
        if emission is None:
            emission = np.zeros((SIZE, SIZE, 3), np.uint8)

        if entry.get("height_grain"):
            amount = float(entry["height_grain"])
            noise = fbm(SIZE, 64, 64, octaves=3, seed=sum(ord(c) for c in ppr_id) + 17)
            height = np.clip(height.astype(np.float32) + (noise - 0.5) * 2.0 * amount * 255.0, 0, 255)
            height = np.rint(height).astype(np.uint8)

        # Keep relative roughness inside the 8-bit range; community maps often
        # contain hard 0/1 plateaus that would clip the effective roughness.
        rough = np.clip(rough.astype(np.float32) * 0.90 + 12.75, 12.0, 243.0).astype(np.uint8)

        save_srgb(target / f"{ppr_id}_albedo.png", albedo.astype(np.float32) / 255.0)
        save_srgb(target / f"{ppr_id}_normal.png", resize_normal(normal).astype(np.float32) / 255.0)
        save_linear(target / f"{ppr_id}_roughness.png", resize_scalar(rough).astype(np.float32) / 255.0)
        save_linear(target / f"{ppr_id}_height.png", resize_scalar(height).astype(np.float32) / 255.0)
        save_linear(target / f"{ppr_id}_ao.png", resize_scalar(ao).astype(np.float32) / 255.0)
        save_linear(target / f"{ppr_id}_metallic.png", resize_scalar(metal).astype(np.float32) / 255.0)
        save_srgb(target / f"{ppr_id}_emissive.png", resize_rgb(emission).astype(np.float32) / 255.0)
        save_linear(target / f"{ppr_id}_transmittance.png", resize_scalar(trans).astype(np.float32) / 255.0)
        save_linear(target / f"{ppr_id}_absorption.png", resize_scalar(absorb).astype(np.float32) / 255.0)

        source_meta = meta.get(source_id, {})
        if emission is not None and int(emission.max()) == 0:
            emissive_strength = 0.0
        source_graph = ROOT / "kb" / "community-sources" / f"{source_id}.ptex"
        seed_applied = False
        if source_graph.is_file():
            graph_data = json.loads(source_graph.read_text())
            seed_applied = graph_data.get("seed_int") == entry.get("seed")
        else:
            source_graph = ROOT / "kb" / "raw" / "ptex" / f"{source_id}.ptex"
        record = {
            "id": ppr_id,
            "source_id": source_id,
            "seed": entry.get("seed"),
            "seed_applied": seed_applied,
            "source_title": source_meta.get("title"),
            "source_author": source_meta.get("author"),
            "source_license": source_meta.get("license"),
            "family": entry.get("family"),
            "recipe_cards": entry.get("cards", []),
            "fallback_channels": sorted(set(fallback_used)),
            "rendered_by": "material-maker-1.8-patched" if not fallback_used else "material-maker + fallback",
            "notes": entry.get("notes", ""),
            "representation": doc.get("representation", prior.get("representation", "terrain")),
            "graph_seed": entry.get("seed"),
            "emissive": prior.get("emissive", [0.0, 0.0, 0.0]),
            "emissive_strength": emissive_strength,
            "metallic": float(prior.get("metallic", metallic_ref)),
            "transmission": float(prior.get("transmission", 1.0)),
            "absorption": float(prior.get("absorption", 0.0)),
        }
        if source_graph.is_file():
            shutil.copy2(source_graph, target / f"{ppr_id}.ptex")
        source_preview = ROOT / "kb" / "raw" / "previews" / f"{source_id}.webp"
        if source_preview.is_file():
            shutil.copy2(source_preview, target / "source-preview.webp")
        (target / "material.json").write_text(json.dumps(record, indent=2) + "\n")
        report.append(record)
        credits.append({
            "ppr_id": ppr_id,
            "source_id": source_id,
            "title": source_meta.get("title"),
            "author": source_meta.get("author"),
            "license": source_meta.get("license"),
        })
        print(f"{ppr_id:14s} <- {source_id:4s} {source_meta.get('title','')} "
              f"fallback={','.join(sorted(set(fallback_used))) or 'none'}")

    (args.out / "manifest.json").write_text(json.dumps(report, indent=2) + "\n")
    lines = ["# Community material credits", "",
             "| PPR id | source id | title | author | license |", "|---|---|---|---|---|"]
    for item in credits:
        source = "PPR authored" if item["source_id"] == "authored" else (
            f"[{item['source_id']}](https://www.materialmaker.org/material?id={item['source_id']})")
        lines.append(f"| `{item['ppr_id']}` | {source} | "
                     f"{item['title'] or ''} | {item['author'] or ''} | {item['license'] or 'UNKNOWN'} |")
    (args.out / "credits.md").write_text("\n".join(lines) + "\n")
    print(f"normalized {len(report)} materials into {args.out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
