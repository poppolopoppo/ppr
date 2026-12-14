"""Shared image and QA helpers for the PPR material gates."""

from __future__ import annotations

import math
from pathlib import Path

import cv2
import numpy as np


def load_rgb(path: Path) -> np.ndarray | None:
    image = cv2.imread(str(path), cv2.IMREAD_UNCHANGED)
    if image is None:
        return None
    if image.ndim == 2:
        image = np.stack([image] * 3, axis=-1)
    if image.ndim != 3:
        return None
    if image.shape[2] == 4:
        image = image[..., :3]
    # cv2.imread returns BGR for colour images; the maps and the shader are RGB.
    image = cv2.cvtColor(image, cv2.COLOR_BGR2RGB)
    if image.dtype == np.uint8:
        image = image.astype(np.float32) / 255.0
    elif image.dtype == np.uint16:
        image = image.astype(np.float32) / 65535.0
    else:
        image = image.astype(np.float32)
    return np.clip(image, 0.0, 1.0)


def load_scalar(path: Path) -> np.ndarray | None:
    image = cv2.imread(str(path), cv2.IMREAD_UNCHANGED)
    if image is None:
        return None
    if image.ndim == 3:
        image = image[..., 0]
    if image.dtype == np.uint8:
        image = image.astype(np.float32) / 255.0
    elif image.dtype == np.uint16:
        image = image.astype(np.float32) / 65535.0
    else:
        image = image.astype(np.float32)
    return np.clip(image, 0.0, 1.0)


def seam_metrics(image: np.ndarray) -> dict[str, float]:
    """Compare wrap-edge differences with interior neighbour differences."""
    if image.ndim == 2:
        image = image[..., None]
    horizontal = image[:, 0, :] - image[:, -1, :]
    vertical = image[0, :, :] - image[-1, :, :]
    # Compare the border's mean discontinuity with the 95th percentile of
    # interior discontinuities. A few legitimate joint pixels at the border
    # cannot dominate the statistic, while a texture-wide seam still does.
    seam_h = float(np.mean(np.abs(horizontal)))
    seam_v = float(np.mean(np.abs(vertical)))
    interior_h = (float(np.percentile(np.abs(image[:, 1:-1, :] - image[:, 2:, :]), 95))
                  if image.shape[1] > 3 else 0.0)
    interior_v = (float(np.percentile(np.abs(image[1:-1, :, :] - image[2:, :, :]), 95))
                  if image.shape[0] > 3 else 0.0)
    # A constant map has zero seam and zero interior difference; its ratio is
    # undefined but not a tiling failure.
    ratio_h = 0.0 if seam_h < 1e-6 and interior_h < 1e-6 else seam_h / max(interior_h, 1e-5)
    ratio_v = 0.0 if seam_v < 1e-6 and interior_v < 1e-6 else seam_v / max(interior_v, 1e-5)
    return {
        "seam_h": round(seam_h, 6),
        "seam_v": round(seam_v, 6),
        "interior_h": round(interior_h, 6),
        "interior_v": round(interior_v, 6),
        "ratio_h": round(ratio_h, 4),
        "ratio_v": round(ratio_v, 4),
        "ratio_max": round(max(ratio_h, ratio_v), 4),
    }


def scalar_stats(image: np.ndarray) -> dict[str, float]:
    flat = image.reshape(-1)
    return {
        "min": round(float(flat.min()), 6),
        "max": round(float(flat.max()), 6),
        "mean": round(float(flat.mean()), 6),
        "std": round(float(flat.std()), 6),
        "clip_low": round(float(np.mean(flat <= 0.01)), 6),
        "clip_high": round(float(np.mean(flat >= 0.99)), 6),
    }


def rgb_stats(image: np.ndarray) -> dict[str, float]:
    flat = image.reshape(-1, 3)
    return {
        "mean_r": round(float(flat[:, 0].mean()), 6),
        "mean_g": round(float(flat[:, 1].mean()), 6),
        "mean_b": round(float(flat[:, 2].mean()), 6),
        "std": round(float(flat.std()), 6),
        "black": round(float(np.mean(flat.max(axis=1) <= 0.02)), 6),
        "white": round(float(np.mean(flat.min(axis=1) >= 0.98)), 6),
    }


def normal_metrics(image: np.ndarray) -> dict[str, float]:
    xyz = image * 2.0 - 1.0
    length = np.sqrt(np.sum(xyz * xyz, axis=-1))
    return {
        "unit_fraction": round(float(np.mean(np.abs(length - 1.0) <= 0.05)), 6),
        "mean_x": round(float(xyz[..., 0].mean()), 6),
        "mean_y": round(float(xyz[..., 1].mean()), 6),
        "mean_z": round(float(xyz[..., 2].mean()), 6),
        "std": round(float(xyz.std()), 6),
    }


def sample_wrap(image: np.ndarray, u: np.ndarray, v: np.ndarray) -> np.ndarray:
    height, width = image.shape[:2]
    px = np.mod(u * width, width).astype(np.int32)
    py = np.mod((1.0 - v) * height, height).astype(np.int32)
    px = np.clip(px, 0, width - 1)
    py = np.clip(py, 0, height - 1)
    return image[py, px]


def normalize(vector: np.ndarray) -> np.ndarray:
    length = np.sqrt(np.sum(vector * vector, axis=-1, keepdims=True))
    return vector / np.maximum(length, 1e-6)


def lights() -> list[tuple[str, np.ndarray]]:
    return [
        ("key", normalize(np.array([-0.55, -0.55, 0.65], np.float32))),
        ("fill", normalize(np.array([0.75, -0.15, 0.45], np.float32))),
        ("rim", normalize(np.array([0.05, 0.85, 0.25], np.float32))),
    ]


def shade(normal: np.ndarray, albedo: np.ndarray, roughness: np.ndarray, light: np.ndarray) -> np.ndarray:
    diffuse = np.clip(np.sum(normal * light, axis=-1), 0.0, 1.0)[..., None]
    view = np.array([0.0, 0.0, 1.0], np.float32)
    halfway = normalize(light + view)
    specular = np.clip(np.sum(normal * halfway, axis=-1), 0.0, 1.0) ** (2.0 + 120.0 * np.square(1.0 - roughness))
    return albedo * (0.18 + 0.82 * diffuse) + specular[..., None] * 0.12


def render_contact_sheet(
    albedo: np.ndarray,
    normal_map: np.ndarray,
    roughness: np.ndarray,
    ao: np.ndarray,
    output: Path,
    *,
    size: int = 256,
) -> None:
    albedo = cv2.resize(albedo, (size, size), interpolation=cv2.INTER_AREA)
    normal_map = cv2.resize(normal_map, (size, size), interpolation=cv2.INTER_AREA)
    roughness = cv2.resize(roughness, (size, size), interpolation=cv2.INTER_AREA)
    ao = cv2.resize(ao, (size, size), interpolation=cv2.INTER_AREA)
    normal_xyz = normalize(normal_map * 2.0 - 1.0)

    yy, xx = np.mgrid[0:size, 0:size].astype(np.float32)
    u = (xx + 0.5) / size
    v = (yy + 0.5) / size

    # plane: repeat the tile twice in each direction
    plane_u = np.mod(u * 2.0, 1.0)
    plane_v = np.mod(v * 2.0, 1.0)
    plane_albedo = sample_wrap(albedo, plane_u, plane_v)
    plane_rough = sample_wrap(roughness[..., None], plane_u, plane_v)[..., 0]
    plane_ao = sample_wrap(ao[..., None], plane_u, plane_v)[..., 0]
    tangent_normal = sample_wrap(normal_xyz, plane_u, plane_v)
    plane_normal = normalize(np.stack([
        tangent_normal[..., 0],
        tangent_normal[..., 1],
        tangent_normal[..., 2],
    ], axis=-1))

    # sphere: spherical UV, tangent basis from the sphere frame
    dx = (xx + 0.5) / size * 2.0 - 1.0
    dy = 1.0 - (yy + 0.5) / size * 2.0
    radius2 = dx * dx + dy * dy
    inside = radius2 <= 1.0
    dz = np.sqrt(np.maximum(1.0 - radius2, 0.0))
    sphere_normal = normalize(np.stack([dx, dy, dz], axis=-1))
    sphere_u = np.mod(0.5 + np.arctan2(dx, np.maximum(dz, 1e-5)) / (2.0 * math.pi), 1.0)
    sphere_v = np.mod(0.5 + np.arcsin(np.clip(dy, -1.0, 1.0)) / math.pi, 1.0)
    sphere_albedo = sample_wrap(albedo, sphere_u, sphere_v)
    sphere_rough = sample_wrap(roughness[..., None], sphere_u, sphere_v)[..., 0]
    sphere_ao = sample_wrap(ao[..., None], sphere_u, sphere_v)[..., 0]
    tangent = normalize(np.cross(np.array([0.0, 1.0, 0.0], np.float32), sphere_normal))
    bitangent = np.cross(sphere_normal, tangent)
    sample_normal = sample_wrap(normal_xyz, sphere_u, sphere_v)
    sphere_mapped = normalize(
        tangent * sample_normal[..., 0:1] + bitangent * sample_normal[..., 1:2] +
        sphere_normal * sample_normal[..., 2:3]
    )
    sphere_mapped = np.where(inside[..., None], sphere_mapped, sphere_normal)

    tiles = []
    for name, light in lights():
        plane = shade(plane_normal, plane_albedo, plane_rough, light) * plane_ao[..., None]
        sphere = shade(sphere_mapped, sphere_albedo, sphere_rough, light) * sphere_ao[..., None]
        sphere = np.where(inside[..., None], sphere, np.array([0.03, 0.035, 0.045], np.float32))
        tiles.append((name, plane, sphere))

    sheet = np.zeros((size * 2, size * 3, 3), np.float32)
    for column, (name, plane, sphere) in enumerate(tiles):
        sheet[0:size, column * size:(column + 1) * size] = plane
        sheet[size:size * 2, column * size:(column + 1) * size] = sphere

    sheet = np.clip(sheet, 0.0, 1.0)
    sheet = np.rint(sheet * 255.0).astype(np.uint8)
    image = cv2.cvtColor(sheet, cv2.COLOR_RGB2BGR)
    for column, (name, _, _) in enumerate(tiles):
        cv2.putText(image, f"{name} / plane", (column * size + 8, 22), cv2.FONT_HERSHEY_SIMPLEX, 0.45,
                    (240, 240, 240), 1, cv2.LINE_AA)
        cv2.putText(image, f"{name} / sphere", (column * size + 8, size + 22), cv2.FONT_HERSHEY_SIMPLEX, 0.45,
                    (240, 240, 240), 1, cv2.LINE_AA)
    output.parent.mkdir(parents=True, exist_ok=True)
    cv2.imwrite(str(output), image)
