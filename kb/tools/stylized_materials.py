#!/usr/bin/env python3
"""Deterministic stylized PBR maps from the technique-card recipes.

Material Maker community graphs are read-only references. The native Material
Maker exporter was unstable on this host (see kb/problems.md), so this renderer
implements the same card operations directly. Forge still compresses/packs the
result.
"""

from __future__ import annotations

import json
import math
from dataclasses import dataclass, field
from pathlib import Path
from typing import Callable

import cv2
import numpy as np
from PIL import Image, PngImagePlugin

ROOT = Path(__file__).resolve().parents[1]
SIZE = 256
OUT = ROOT / "generated"


# ------------------------------------------------------------------
# periodic primitives
# ------------------------------------------------------------------

def smoothstep(edge0: float, edge1: float, x: np.ndarray) -> np.ndarray:
    denominator = edge1 - edge0
    if abs(denominator) < 1e-6:
        denominator = 1e-6 if denominator >= 0.0 else -1e-6
    t = np.clip((x - edge0) / denominator, 0.0, 1.0)
    return t * t * (3.0 - 2.0 * t)


def value_noise(size: int, gx: int, gy: int, seed: int) -> np.ndarray:
    rng = np.random.default_rng(seed)
    gx, gy = max(1, int(gx)), max(1, int(gy))
    grid = rng.random((gy, gx), dtype=np.float32)
    x = np.arange(size, dtype=np.float32) + 0.5
    y = np.arange(size, dtype=np.float32) + 0.5
    fx = x * gx / size
    fy = y * gy / size
    ix = np.floor(fx).astype(np.int32)
    iy = np.floor(fy).astype(np.int32)
    tx = fx - ix
    ty = fy - iy
    tx = tx * tx * (3.0 - 2.0 * tx)
    ty = ty * ty * (3.0 - 2.0 * ty)
    x0, x1 = ix % gx, (ix + 1) % gx
    y0, y1 = iy % gy, (iy + 1) % gy
    g00 = grid[np.ix_(y0, x0)]
    g10 = grid[np.ix_(y0, x1)]
    g01 = grid[np.ix_(y1, x0)]
    g11 = grid[np.ix_(y1, x1)]
    a = g00 * (1 - tx)[None, :] + g10 * tx[None, :]
    b = g01 * (1 - tx)[None, :] + g11 * tx[None, :]
    return (a * (1 - ty)[:, None] + b * ty[:, None]).astype(np.float32)


def fbm(size: int, gx: float, gy: float | None = None, *, octaves: int = 4, seed: int = 1,
        persistence: float = 0.5, lacunarity: float = 2.0) -> np.ndarray:
    gy = gx if gy is None else gy
    total = np.zeros((size, size), np.float32)
    amplitude = 1.0
    norm = 0.0
    for octave in range(octaves):
        total += amplitude * value_noise(size, max(1, round(gx * lacunarity ** octave)),
                                         max(1, round(gy * lacunarity ** octave)), seed + octave * 101)
        norm += amplitude
        amplitude *= persistence
    return np.clip(total / max(norm, 1e-6), 0.0, 1.0)


def voronoi(size: int, gx: int, gy: int, seed: int, *, jitter: float = 1.0,
            stretch_x: float = 1.0, stretch_y: float = 1.0) -> tuple[np.ndarray, np.ndarray, np.ndarray]:
    rng = np.random.default_rng(seed)
    gx, gy = max(1, int(gx)), max(1, int(gy))
    points = rng.random((gy, gx, 2), dtype=np.float32)
    points = 0.5 + (points - 0.5) * jitter
    cell_value = rng.random((gy, gx), dtype=np.float32)
    x = (np.arange(size, dtype=np.float32) + 0.5) / size * gx * stretch_x
    y = (np.arange(size, dtype=np.float32) + 0.5) / size * gy * stretch_y
    xx, yy = np.meshgrid(x, y)
    cell_x = np.floor(xx).astype(np.int32)
    cell_y = np.floor(yy).astype(np.int32)
    f1 = np.full((size, size), 1e9, np.float32)
    f2 = np.full((size, size), 1e9, np.float32)
    nearest = np.zeros((size, size), np.float32)
    for dy in (-1, 0, 1):
        for dx in (-1, 0, 1):
            nx = (cell_x + dx) % gx
            ny = (cell_y + dy) % gy
            px = (np.floor(xx) + dx + points[ny, nx, 0]) / gx / stretch_x
            py = (np.floor(yy) + dy + points[ny, nx, 1]) / gy / stretch_y
            distance = np.hypot((xx / gx / stretch_x) - px, (yy / gy / stretch_y) - py)
            closer = distance < f1
            f2 = np.where(closer, f1, np.minimum(f2, distance))
            nearest = np.where(closer, cell_value[ny, nx], nearest)
            f1 = np.where(closer, distance, f1)
    border = f2 - f1
    return np.clip(f1 / max(f1.max(), 1e-6), 0, 1), np.clip(border / max(border.max(), 1e-6), 0, 1), nearest


def wrap_blur(image: np.ndarray, sigma: float) -> np.ndarray:
    """Separable Gaussian blur with true toroidal borders."""
    image = image.astype(np.float32)
    if sigma <= 0:
        return image
    radius = max(1, int(math.ceil(sigma * 3.0)))
    offsets = np.arange(-radius, radius + 1, dtype=np.float32)
    kernel = np.exp(-(offsets * offsets) / (2.0 * sigma * sigma))
    kernel /= kernel.sum()
    horizontal = np.zeros_like(image)
    for offset, weight in zip(offsets.astype(np.int32), kernel):
        horizontal += weight * np.roll(image, offset, axis=1)
    vertical = np.zeros_like(horizontal)
    for offset, weight in zip(offsets.astype(np.int32), kernel):
        vertical += weight * np.roll(horizontal, offset, axis=0)
    return vertical


def wrap_remap(image: np.ndarray, dx: np.ndarray, dy: np.ndarray) -> np.ndarray:
    height, width = image.shape[:2]
    x = (np.arange(width, dtype=np.float32)[None, :] + dx).astype(np.float32)
    y = (np.arange(height, dtype=np.float32)[:, None] + dy).astype(np.float32)
    return cv2.remap(image.astype(np.float32), x, y, cv2.INTER_LINEAR, borderMode=cv2.BORDER_WRAP)


def warp(image: np.ndarray, field: np.ndarray, amount: float) -> np.ndarray:
    height, width = image.shape[:2]
    dx = (field - 0.5) * amount * width
    dy = (np.roll(field, 37, axis=0) - 0.5) * amount * height
    return wrap_remap(image, dx, dy)


def directional_warp(image: np.ndarray, field: np.ndarray, angle: float, strength: float) -> np.ndarray:
    height, width = image.shape[:2]
    radians = math.radians(angle)
    dx = math.cos(radians) * (field - 0.5) * strength * width
    dy = math.sin(radians) * (field - 0.5) * strength * height
    return wrap_remap(image, dx, dy)


def sobel_wrap(height: np.ndarray) -> tuple[np.ndarray, np.ndarray]:
    height = height.astype(np.float32)
    hm, hp = np.roll(height, 1, axis=1), np.roll(height, -1, axis=1)
    htm = np.roll(np.roll(height, 1, axis=0), 1, axis=1)
    htp = np.roll(np.roll(height, 1, axis=0), -1, axis=1)
    hbm = np.roll(np.roll(height, -1, axis=0), 1, axis=1)
    hbp = np.roll(np.roll(height, -1, axis=0), -1, axis=1)
    gx = ((htp - htm) + 2 * (hp - hm) + (hbp - hbm)) / 8.0
    ht, hb = np.roll(height, 1, axis=0), np.roll(height, -1, axis=0)
    hlt = np.roll(np.roll(height, 1, axis=0), 1, axis=1)
    hrt = np.roll(np.roll(height, 1, axis=0), -1, axis=1)
    hlb = np.roll(np.roll(height, -1, axis=0), 1, axis=1)
    hrb = np.roll(np.roll(height, -1, axis=0), -1, axis=1)
    gy = ((hlb - hlt) + 2 * (hb - ht) + (hrb - hrt)) / 8.0
    return gx, gy


def normal_from_height(height: np.ndarray, strength: float = 6.0) -> np.ndarray:
    gx, gy = sobel_wrap(height)
    normal = np.stack([-gx * strength, -gy * strength, np.ones_like(height)], axis=-1)
    normal /= np.linalg.norm(normal, axis=-1, keepdims=True) + 1e-8
    return np.clip(normal * 0.5 + 0.5, 0.0, 1.0).astype(np.float32)


def ao_from_height(height: np.ndarray, strength: float = 0.7) -> np.ndarray:
    broad = wrap_blur(height, 5.0)
    fine = wrap_blur(height, 1.2)
    cavity = np.maximum(fine - broad, 0.0)
    ao = 0.78 + 0.20 * broad - strength * cavity
    return np.clip(ao, 0.25, 1.0).astype(np.float32)


def gradient_edge(height: np.ndarray, gain: float = 1.0) -> np.ndarray:
    gx, gy = sobel_wrap(height)
    return np.clip(np.hypot(gx, gy) * gain, 0.0, 1.0)


def quantize(image: np.ndarray, steps: int) -> np.ndarray:
    return np.round(image * (steps - 1)) / max(steps - 1, 1)


def tones_step(image: np.ndarray, value: float, width: float) -> np.ndarray:
    return smoothstep(value - width, value + width, image)


def ramp(value: np.ndarray, stops: list[tuple[float, tuple[float, float, float]]]) -> np.ndarray:
    positions = np.array([stop[0] for stop in stops], np.float32)
    colors = np.array([stop[1] for stop in stops], np.float32)
    output = np.empty(value.shape + (3,), np.float32)
    for channel in range(3):
        output[..., channel] = np.interp(value, positions, colors[:, channel])
    return output


def bricks(size: int, rows: int, columns: int, *, row_offset: float = 0.5, mortar: float = 0.05,
           bevel: float = 0.04, seed: int = 1, corner: float = 0.08) -> tuple[np.ndarray, np.ndarray]:
    rng = np.random.default_rng(seed)
    x = (np.arange(size, dtype=np.float32) + 0.5) / size
    y = (np.arange(size, dtype=np.float32) + 0.5) / size
    xx, yy = np.meshgrid(x, y)
    row = np.floor(yy * rows).astype(np.int32)
    # Put the wrap seam inside a brick, not on a mortar joint, and wrap the
    # column index so both sides of the seam identify the same brick.
    shifted_x = (xx + 0.5 / columns) % 1.0
    shifted = (shifted_x * columns + row_offset * (row % 2)) % 1.0
    row_f = (yy * rows) % 1.0
    edge_x = np.minimum(shifted, 1.0 - shifted)
    edge_y = np.minimum(row_f, 1.0 - row_f)
    edge = np.minimum(edge_x, edge_y)
    mask = smoothstep(0.0, mortar, edge)
    column = np.floor(shifted_x * columns + row_offset * (row % 2)).astype(np.int32) % columns
    brick_id = (row % rows) * columns + column
    value = rng.random(rows * columns)[brick_id % (rows * columns)].astype(np.float32)
    height = mask * (0.72 + 0.25 * value)
    height = height + bevel * smoothstep(mortar, mortar + bevel, edge) * 0.2
    # Edge chips are applied to colour/roughness, not height: a chip whose id
    # differs across the x wrap would otherwise create a seam.
    return np.clip(height, 0.0, 1.0), mask


def scattered_shapes(size: int, count: int, radius: float, seed: int, sides: int | None = None) -> np.ndarray:
    rng = np.random.default_rng(seed)
    x = (np.arange(size, dtype=np.float32) + 0.5) / size
    y = (np.arange(size, dtype=np.float32) + 0.5) / size
    xx, yy = np.meshgrid(x, y)
    output = np.zeros((size, size), np.float32)
    for _ in range(count):
        cx, cy = rng.random(2)
        r = radius * (0.55 + 0.9 * rng.random())
        count_sides = int(sides) if sides else int(rng.integers(5, 9))
        angle = rng.random() * math.pi
        dx, dy = xx - cx, yy - cy
        # wrap to the nearest image copy
        dx = (dx + 0.5) % 1.0 - 0.5
        dy = (dy + 0.5) % 1.0 - 0.5
        ca, sa = math.cos(angle), math.sin(angle)
        u, v = ca * dx + sa * dy, -sa * dx + ca * dy
        theta = np.arctan2(v, u)
        poly = r * np.cos(math.pi / count_sides) / np.maximum(np.cos(np.mod(theta, 2 * math.pi / count_sides) - math.pi / count_sides), 0.2)
        mask = smoothstep(1.0, 0.85, np.hypot(u, v) / np.maximum(poly, 1e-3))
        output = np.maximum(output, mask)
    return output


def scattered_arcs(size: int, count: int, radius: float, seed: int) -> np.ndarray:
    """Partial conchoidal arcs, not closed rings."""
    rng = np.random.default_rng(seed)
    x = (np.arange(size, dtype=np.float32) + 0.5) / size
    y = (np.arange(size, dtype=np.float32) + 0.5) / size
    xx, yy = np.meshgrid(x, y)
    output = np.zeros((size, size), np.float32)
    for _ in range(count):
        cx, cy = rng.random(2)
        r = radius * (0.6 + 0.9 * rng.random())
        width = 0.006 + 0.01 * rng.random()
        start = rng.random() * 2 * math.pi
        span = 0.8 + 1.6 * rng.random()
        dx = (xx - cx + 0.5) % 1.0 - 0.5
        dy = (yy - cy + 0.5) % 1.0 - 0.5
        distance = np.hypot(dx, dy)
        angle = np.mod(np.arctan2(dy, dx) - start, 2 * math.pi)
        window = smoothstep(span, span * 0.7, angle)
        arc = np.exp(-np.square((distance - r) / width)) * window
        output = np.maximum(output, arc.astype(np.float32))
    return output


def filaments(size: int, seed: int, count: int = 18) -> np.ndarray:
    rng = np.random.default_rng(seed)
    x = (np.arange(size, dtype=np.float32) + 0.5) / size
    y = (np.arange(size, dtype=np.float32) + 0.5) / size
    xx, yy = np.meshgrid(x, y)
    output = np.zeros((size, size), np.float32)
    for _ in range(count):
        base = rng.random()
        amp = 0.02 + 0.06 * rng.random()
        freq = 1 + int(rng.integers(1, 4))
        line = base + amp * np.sin(2 * math.pi * (freq * xx + rng.random())) + 0.01 * np.sin(2 * math.pi * 7 * yy)
        dist = np.abs((yy - line + 0.5) % 1.0 - 0.5)
        output = np.maximum(output, smoothstep(0.012 + 0.01 * rng.random(), 0.0, dist))
    return output


def lobes(size: int, seed: int, cells: int = 6, softness: float = 0.25) -> np.ndarray:
    f1, border, _ = voronoi(size, cells, cells, seed, jitter=0.9)
    mask = smoothstep(softness, 0.0, f1)
    return np.clip(mask * 0.7 + (1.0 - border) * 0.5, 0.0, 1.0)


def height_to_roughness(height: np.ndarray, base: float, variation: float, seed: int) -> np.ndarray:
    micro = fbm(height.shape[0], 24, 24, octaves=3, seed=seed)
    rough = base + (micro - 0.5) * variation + (0.5 - height) * variation * 0.8
    return np.clip(rough, 0.08, 0.98).astype(np.float32)


# ------------------------------------------------------------------
# material families
# ------------------------------------------------------------------

@dataclass
class Maps:
    albedo: np.ndarray
    normal: np.ndarray
    roughness: np.ndarray
    height: np.ndarray
    ao: np.ndarray
    metallic: np.ndarray
    emissive: np.ndarray
    transmittance: np.ndarray
    absorption: np.ndarray
    family: str


@dataclass
class Spec:
    id: str
    family: str
    palette: list[tuple[float, tuple[float, float, float]]]
    params: dict = field(default_factory=dict)
    metallic: float = 0.0
    emissive: tuple[float, float, float] = (0.0, 0.0, 0.0)
    emissive_strength: float = 0.0
    transmission: float = 1.0
    absorption: float = 0.0
    normal_strength: float = 5.0
    representation: str = "terrain"
    notes: str = ""


def render_sediment(spec: Spec) -> Maps:
    p = spec.params
    size = SIZE
    seed = p.get("seed", 1)
    beds = fbm(size, p.get("beds_x", 2), p.get("beds_y", 14), octaves=4, seed=seed, persistence=0.55)
    laminae = fbm(size, p.get("lam_x", 8), p.get("lam_y", 48), octaves=3, seed=seed + 7, persistence=0.5)
    laminae = tones_step(laminae, 0.5, p.get("lam_width", 0.12))
    height = np.clip(beds * p.get("bed_gain", 0.75) + laminae * p.get("lam_gain", 0.25), 0.0, 1.0)
    height = warp(height, fbm(size, 4, 4, octaves=3, seed=seed + 11), p.get("warp", 0.035))
    height = np.clip(height * p.get("relief", 1.0), 0.0, 1.0)
    grain = fbm(size, 64, 64, octaves=3, seed=seed + 19)
    height = np.clip(height * 0.9 + grain * p.get("grain", 0.1), 0.0, 1.0)
    albedo = ramp(height, spec.palette)
    albedo *= (0.88 + 0.24 * grain[..., None])
    albedo = np.clip(albedo, 0.0, 1.0)
    roughness = height_to_roughness(height, p.get("rough", 0.75), p.get("rough_var", 0.1), seed + 23)
    if p.get("speckle", 0) > 0:
        speck = (fbm(size, 80, 80, octaves=2, seed=seed + 29) > 0.72).astype(np.float32)
        albedo = np.clip(albedo + speck[..., None] * p["speckle"] * np.array([0.12, 0.10, 0.08]), 0, 1)
        roughness = np.clip(roughness + speck * 0.04, 0, 1)
    return Maps(albedo, normal_from_height(height, spec.normal_strength), roughness, height,
                ao_from_height(height, p.get("ao", 0.7)), np.full((size, size), spec.metallic, np.float32),
                np.zeros((size, size, 3), np.float32), np.full((size, size), 1.0, np.float32),
                np.zeros((size, size), np.float32), "sediment")


def render_jointed(spec: Spec) -> Maps:
    p = spec.params
    size = SIZE
    seed = p.get("seed", 2)
    columns = int(p.get("columns", 7))
    rng = np.random.default_rng(seed)
    widths = 0.65 + 0.7 * rng.random(columns)
    boundaries = np.concatenate([[0.0], np.cumsum(widths) / widths.sum()])
    x = (np.arange(size, dtype=np.float32) + 0.5) / size
    y = (np.arange(size, dtype=np.float32) + 0.5) / size
    xx, yy = np.meshgrid(x, y)
    # The 4 m wrap is a face, not a joint; this avoids a derivative crease at
    # the tile border while keeping the column pattern periodic.
    xx = (xx + p.get("offset", 0.37)) % 1.0
    column = np.clip(np.searchsorted(boundaries, xx, side="right") - 1, 0, columns - 1)
    left = boundaries[column]
    right = boundaries[np.minimum(column + 1, columns)]
    frac = (xx - left) / np.maximum(right - left, 1e-5)
    vertical = np.minimum(frac, 1.0 - frac)
    # each column has one or two cross-joints at random heights
    cross_a = rng.random(columns)
    cross_b = (cross_a + 0.35 + 0.3 * rng.random(columns)) % 1.0
    distance_a = np.abs((yy - cross_a[column] + 0.5) % 1.0 - 0.5)
    distance_b = np.abs((yy - cross_b[column] + 0.5) % 1.0 - 0.5)
    cross = np.minimum(distance_a, distance_b)
    joint = np.minimum(vertical * 0.9, cross)
    joint_mask = smoothstep(0.055, 0.0, joint)
    plateau = rng.random(columns).astype(np.float32)[column]
    face = 0.62 + 0.18 * plateau
    # The joint floor is a single value on both sides of the wrap, so the
    # column plateaus cannot create a seam at x=0/1.
    height = face * (1.0 - joint_mask) + p.get("joint_floor", 0.28) * joint_mask
    grain = fbm(size, 26, 26, octaves=4, seed=seed + 3)
    height = np.clip(height * 0.88 + grain * 0.12, 0.0, 1.0)
    albedo = ramp(height, spec.palette)
    albedo *= (0.88 + 0.24 * grain[..., None])
    roughness = height_to_roughness(height, p.get("rough", 0.72), p.get("rough_var", 0.16), seed + 5)
    return Maps(np.clip(albedo, 0, 1), normal_from_height(height, spec.normal_strength), roughness, height,
                ao_from_height(height, 0.8), np.full((size, size), spec.metallic, np.float32),
                np.zeros((size, size, 3), np.float32), np.full((size, size), 1.0, np.float32),
                np.zeros((size, size), np.float32), "jointed")


def render_granular(spec: Spec) -> Maps:
    p = spec.params
    size = SIZE
    seed = p.get("seed", 3)
    f1, border, cells = voronoi(size, p.get("grains", 26), p.get("grains", 26), seed, jitter=0.9)
    speck = fbm(size, 80, 80, octaves=2, seed=seed + 9)
    height = np.clip(0.55 + 0.35 * cells + 0.1 * speck, 0.0, 1.0)
    albedo = ramp(cells * 0.75 + height * 0.25, spec.palette)
    albedo *= (0.82 + 0.36 * speck[..., None])
    roughness = height_to_roughness(height, p.get("rough", 0.6), 0.16, seed + 3)
    return Maps(np.clip(albedo, 0, 1), normal_from_height(height, spec.normal_strength), roughness, height,
                ao_from_height(height, 0.55), np.full((size, size), spec.metallic, np.float32),
                np.zeros((size, size, 3), np.float32), np.full((size, size), 1.0, np.float32),
                np.zeros((size, size), np.float32), "granular")


def render_folded(spec: Spec) -> Maps:
    p = spec.params
    size = SIZE
    seed = p.get("seed", 4)
    bands = fbm(size, p.get("bands", 3), p.get("bands_y", 28), octaves=4, seed=seed, persistence=0.55)
    field = fbm(size, 3, 3, octaves=3, seed=seed + 3)
    folded = directional_warp(bands, field, p.get("angle", 20), p.get("fold", 0.3))
    folded = warp(folded, field, p.get("warp", 0.03))
    height = np.clip(folded, 0, 1)
    albedo = ramp(height, spec.palette)
    grain = fbm(size, 64, 64, octaves=2, seed=seed + 7)
    albedo *= (0.9 + 0.2 * grain[..., None])
    roughness = height_to_roughness(height, p.get("rough", 0.55), 0.12, seed + 11)
    return Maps(np.clip(albedo, 0, 1), normal_from_height(height, spec.normal_strength), roughness, height,
                ao_from_height(height, 0.6), np.full((size, size), spec.metallic, np.float32),
                np.zeros((size, size, 3), np.float32), np.full((size, size), 1.0, np.float32),
                np.zeros((size, size), np.float32), "folded")


def render_vesicular(spec: Spec) -> Maps:
    p = spec.params
    size = SIZE
    seed = p.get("seed", 5)
    f1, border, _ = voronoi(size, p.get("holes", 14), p.get("holes_y", 20), seed, jitter=0.95,
                            stretch_x=1.0, stretch_y=0.7)
    holes = smoothstep(0.20, 0.0, f1)
    holes = wrap_blur(holes, p.get("soft", 1.6))
    rim = gradient_edge(holes, 4.0)
    base = fbm(size, 18, 18, octaves=4, seed=seed + 3)
    height = np.clip(base * 0.58 + (1.0 - holes) * 0.32 + rim * 0.1, 0.0, 1.0)
    albedo = ramp(height, spec.palette)
    albedo *= (0.84 + 0.32 * base[..., None])
    albedo = np.clip(albedo * (1.0 - 0.35 * holes[..., None]), 0, 1)
    roughness = height_to_roughness(height, p.get("rough", 0.88), p.get("rough_var", 0.2), seed + 5)
    return Maps(np.clip(albedo, 0, 1), normal_from_height(height, spec.normal_strength), roughness, height,
                ao_from_height(height, 0.9), np.full((size, size), spec.metallic, np.float32),
                np.zeros((size, size, 3), np.float32), np.full((size, size), 1.0, np.float32),
                np.zeros((size, size), np.float32), "vesicular")


def render_glassy(spec: Spec) -> Maps:
    p = spec.params
    size = SIZE
    seed = p.get("seed", 6)
    scars = scattered_arcs(size, p.get("scars", 8), p.get("radius", 0.22), seed)
    rim = gradient_edge(scars, 3.0)
    height = np.clip(0.52 + 0.04 * fbm(size, 6, 6, octaves=3, seed=seed + 3) - scars * 0.12 - rim * 0.06, 0.0, 1.0)
    albedo = ramp(0.25 + 0.5 * scars + 0.25 * rim, spec.palette)
    roughness = np.clip(p.get("rough", 0.12) + 0.22 * rim + 0.04 * (1 - scars), 0.02, 0.5)
    return Maps(np.clip(albedo, 0, 1), normal_from_height(height, spec.normal_strength), roughness, height,
                ao_from_height(height, 0.3), np.full((size, size), spec.metallic, np.float32),
                np.zeros((size, size, 3), np.float32), np.full((size, size), 1.0, np.float32),
                np.zeros((size, size), np.float32), "glassy")


def render_breccia(spec: Spec) -> Maps:
    p = spec.params
    size = SIZE
    seed = p.get("seed", 13)
    clasts = scattered_shapes(size, p.get("clasts", 22), p.get("clast_radius", 0.09), seed, sides=6)
    chips = scattered_shapes(size, p.get("chips", 40), p.get("chip_radius", 0.04), seed + 3, sides=5)
    clast_mask = np.clip(clasts + chips * 0.65, 0.0, 1.0)
    cement = fbm(size, 18, 18, octaves=4, seed=seed + 7)
    edges = gradient_edge(clast_mask, 3.0)
    height = np.clip(clast_mask * 0.55 + cement * 0.25 + edges * 0.15, 0.0, 1.0)
    albedo = ramp(height, spec.palette)
    albedo = albedo * (0.78 + 0.34 * cement[..., None]) + clast_mask[..., None] * 0.08
    roughness = np.clip(p.get("rough", 0.78) + 0.12 * cement - 0.10 * clast_mask, 0.3, 0.98)
    return Maps(np.clip(albedo, 0, 1), normal_from_height(height, spec.normal_strength), roughness, height,
                ao_from_height(height, 0.7), np.full((size, size), spec.metallic, np.float32),
                np.zeros((size, size, 3), np.float32), np.full((size, size), 1.0, np.float32),
                np.zeros((size, size), np.float32), "breccia")


def render_evaporite(spec: Spec) -> Maps:
    p = spec.params
    size = SIZE
    seed = p.get("seed", 7)
    f1, border, cells = voronoi(size, p.get("cells", 10), p.get("cells", 10), seed, jitter=0.4,
                                stretch_x=p.get("stretch_x", 1.0), stretch_y=p.get("stretch_y", 1.0))
    steps = p.get("steps", 5.0)
    stepped = np.floor((1.0 - f1) * steps) / steps
    rim = smoothstep(0.16, 0.0, border) * float(p.get("joint", 1.0))
    height = np.clip(0.28 + stepped * 0.42 + rim * 0.22, 0.0, 1.0)
    albedo = ramp(height, spec.palette)
    albedo = np.clip(albedo + rim[..., None] * 0.12, 0, 1)
    micro = fbm(size, 32, 32, octaves=3, seed=seed + 5)
    roughness = np.clip(p.get("rough", 0.3) + rim * 0.25 + 0.06 * (1 - height) + 0.11 * micro, 0.05, 0.8)
    trans = np.clip(0.65 + 0.25 * (1.0 - rim), 0, 1)
    absorb = np.clip(0.15 * rim, 0, 1)
    return Maps(np.clip(albedo, 0, 1), normal_from_height(height, spec.normal_strength), roughness, height,
                ao_from_height(height, 0.5), np.full((size, size), spec.metallic, np.float32),
                np.zeros((size, size, 3), np.float32), trans.astype(np.float32), absorb.astype(np.float32),
                "evaporite")


def render_vein(spec: Spec) -> Maps:
    p = spec.params
    size = SIZE
    seed = p.get("seed", 8)
    host = fbm(size, 14, 14, octaves=4, seed=seed)
    # branching veins from a few sine paths
    vein = np.zeros((size, size), np.float32)
    x = (np.arange(size, dtype=np.float32) + 0.5) / size
    y = (np.arange(size, dtype=np.float32) + 0.5) / size
    xx, yy = np.meshgrid(x, y)
    for index in range(p.get("veins", 3)):
        base = 0.2 + 0.6 * (index + 0.5) / p.get("veins", 3)
        path = base + 0.06 * np.sin(2 * math.pi * (2 * yy + index * 0.3)) + 0.03 * np.sin(2 * math.pi * (5 * yy + index))
        dist = np.abs((xx - path + 0.5) % 1.0 - 0.5)
        vein = np.maximum(vein, np.exp(-np.square(dist / float(p.get("vein_width", 0.022)))).astype(np.float32))
    vein = wrap_blur(vein, 1.0)
    height = np.clip(host * 0.55 + vein * 0.45, 0, 1)
    metal_mask = smoothstep(float(p.get("metal_lo", 0.30)), float(p.get("metal_hi", 0.60)), vein)
    albedo = ramp(height, spec.palette)
    metal_color = np.array(p.get("metal_color", [0.72, 0.35, 0.16]), np.float32)
    albedo = albedo * (1.0 - metal_mask[..., None]) + metal_color * metal_mask[..., None]
    albedo = np.clip(albedo * (0.92 + 0.16 * host[..., None]), 0, 1)
    roughness = np.where(metal_mask > 0.5, 0.32 + 0.12 * host, 0.72 + 0.12 * (1 - host))
    return Maps(np.clip(albedo, 0, 1), normal_from_height(height, spec.normal_strength),
                np.clip(roughness, 0, 1), height, ao_from_height(height, 0.7),
                (metal_mask * spec.metallic).astype(np.float32), np.zeros((size, size, 3), np.float32),
                np.full((size, size), 1.0, np.float32), np.zeros((size, size), np.float32), "vein")


def render_native_metal(spec: Spec) -> Maps:
    p = spec.params
    size = SIZE
    seed = p.get("seed", 9)
    f1, border, cells = voronoi(size, p.get("facets", 18), p.get("facets", 18), seed, jitter=0.8)
    facets = smoothstep(0.08, 0.0, border)
    height = np.clip(0.45 + 0.25 * cells - facets * 0.12 + 0.15 * f1, 0, 1)
    albedo = ramp(height, spec.palette)
    albedo *= (0.85 + 0.3 * cells[..., None])
    roughness = np.clip(0.25 + 0.25 * f1 + 0.12 * facets, 0.1, 0.7)
    return Maps(np.clip(albedo, 0, 1), normal_from_height(height, spec.normal_strength), roughness, height,
                ao_from_height(height, 0.5), np.full((size, size), spec.metallic, np.float32),
                np.zeros((size, size, 3), np.float32), np.full((size, size), 1.0, np.float32),
                np.zeros((size, size), np.float32), "native_metal")


def render_crust(spec: Spec) -> Maps:
    p = spec.params
    size = SIZE
    seed = p.get("seed", 10)
    scale = fbm(size, 10, 10, octaves=4, seed=seed)
    flakes = fbm(size, 24, 24, octaves=3, seed=seed + 3)
    plates = scattered_shapes(size, p.get("scales", 18), p.get("scale_radius", 0.08), seed + 5, sides=6)
    edge = gradient_edge(scale, 2.0) + gradient_edge(plates, 3.0) * 0.6
    height = np.clip(scale * 0.45 + flakes * 0.20 + plates * 0.25 + edge * 0.10, 0, 1)
    albedo = ramp(height, spec.palette)
    albedo *= (0.82 + 0.36 * flakes[..., None])
    roughness = np.clip(0.58 + 0.30 * (1 - height) + 0.10 * flakes, 0.35, 0.98)
    return Maps(np.clip(albedo, 0, 1), normal_from_height(height, spec.normal_strength), roughness, height,
                ao_from_height(height, 0.65), np.full((size, size), spec.metallic, np.float32),
                np.zeros((size, size, 3), np.float32), np.full((size, size), 1.0, np.float32),
                np.zeros((size, size), np.float32), "crust")


def render_crystal(spec: Spec) -> Maps:
    p = spec.params
    size = SIZE
    seed = p.get("seed", 11)
    pockets = scattered_shapes(size, p.get("pockets", 6), p.get("pocket_radius", 0.14), seed,
                               sides=p.get("sides"))
    facet_f1, facet_border, _ = voronoi(size, 9, 9, seed + 3, jitter=0.7)
    facet = smoothstep(0.12, 0.0, facet_border) * pockets
    height = np.clip(pockets * 0.65 + facet * 0.25 + fbm(size, 18, 18, octaves=2, seed=seed + 7) * 0.1, 0, 1)
    albedo = ramp(height, spec.palette)
    albedo = np.clip(albedo + pockets[..., None] * 0.16 + facet[..., None] * 0.08, 0, 1)
    gem = smoothstep(0.35, 0.65, pockets)
    roughness = p.get("host_rough", 0.8) + (p.get("gem_rough", 0.2) - p.get("host_rough", 0.8)) * gem + 0.10 * facet
    glow = pockets * spec.emissive_strength
    emissive = glow[..., None] * np.array(spec.emissive, np.float32)
    return Maps(np.clip(albedo, 0, 1), normal_from_height(height, spec.normal_strength),
                roughness.astype(np.float32), height, ao_from_height(height, 0.6),
                np.full((size, size), spec.metallic, np.float32), emissive.astype(np.float32),
                np.full((size, size), spec.transmission, np.float32),
                np.full((size, size), spec.absorption, np.float32), "crystal")


def render_ice(spec: Spec) -> Maps:
    p = spec.params
    size = SIZE
    seed = p.get("seed", 12)
    sheets = fbm(size, 3, 3, octaves=3, seed=seed)
    cracks = gradient_edge(sheets, 1.2)
    cracks = smoothstep(0.25, 0.55, cracks)
    bubbles = scattered_shapes(size, p.get("bubbles", 20), 0.03, seed + 3)
    height = np.clip(sheets * 0.25 + bubbles * 0.1 - cracks * 0.08, 0, 1)
    albedo = ramp(height, spec.palette)
    albedo = np.clip(albedo + bubbles[..., None] * 0.15 + cracks[..., None] * 0.05, 0, 1)
    sediment = fbm(size, 6, 6, octaves=3, seed=seed + 11)
    sediment_amount = float(p.get("sediment", 0.0))
    if sediment_amount > 0.0:
        mask = smoothstep(0.40, 0.75, sediment) * sediment_amount
        sediment_color = np.array(p.get("sediment_color", [0.35, 0.30, 0.20]), np.float32)
        albedo = albedo * (1.0 - mask[..., None]) + sediment_color * mask[..., None]
    roughness = np.clip(p.get("rough", 0.16) + cracks * 0.2 + bubbles * 0.1 + mask * 0.25, 0.05, 0.6) if sediment_amount > 0.0 else np.clip(p.get("rough", 0.16) + cracks * 0.2 + bubbles * 0.1, 0.05, 0.6)
    trans = np.clip(0.75 - cracks * 0.4 - bubbles * 0.2 - (mask * 0.4 if sediment_amount > 0.0 else 0.0), 0, 1)
    absorb = np.clip(0.08 + cracks * 0.2, 0, 1)
    return Maps(np.clip(albedo, 0, 1), normal_from_height(height, spec.normal_strength), roughness, height,
                ao_from_height(height, 0.25), np.full((size, size), spec.metallic, np.float32),
                np.zeros((size, size, 3), np.float32), trans.astype(np.float32), absorb.astype(np.float32), "ice")


def render_dirt(spec: Spec) -> Maps:
    p = spec.params
    size = SIZE
    seed = p.get("seed", 13)
    aggregates = fbm(size, 12, 12, octaves=4, seed=seed)
    fine = fbm(size, 48, 48, octaves=4, seed=seed + 3)
    roots = filaments(size, seed + 5, p.get("roots", 8))
    height = np.clip(aggregates * 0.55 + fine * 0.3 + roots * 0.15, 0, 1)
    albedo = ramp(height, spec.palette)
    albedo *= (0.8 + 0.4 * fine[..., None])
    albedo = np.clip(albedo + roots[..., None] * 0.05, 0, 1)
    roughness = np.clip(0.76 + 0.18 * fine + 0.06 * aggregates, 0.55, 0.98)
    return Maps(np.clip(albedo, 0, 1), normal_from_height(height, spec.normal_strength), roughness, height,
                ao_from_height(height, 0.6), np.full((size, size), spec.metallic, np.float32),
                np.zeros((size, size, 3), np.float32), np.full((size, size), 1.0, np.float32),
                np.zeros((size, size), np.float32), "dirt")


def render_filaments(spec: Spec) -> Maps:
    p = spec.params
    size = SIZE
    seed = p.get("seed", 14)
    strands = filaments(size, seed, p.get("strands", 24))
    flow = fbm(size, 4, 16, octaves=3, seed=seed + 3)
    height = np.clip(strands * 0.45 + flow * 0.55, 0, 1)
    albedo = ramp(height, spec.palette)
    albedo = np.where(strands[..., None] > 0.5, albedo * 1.15, albedo * 0.75)
    roughness = np.clip(np.where(strands > 0.5, 0.45, 0.8) + 0.08 * flow, 0.2, 0.95)
    return Maps(np.clip(albedo, 0, 1), normal_from_height(height, spec.normal_strength), roughness, height,
                ao_from_height(height, 0.5), np.full((size, size), spec.metallic, np.float32),
                np.zeros((size, size, 3), np.float32), np.full((size, size), 1.0, np.float32),
                np.zeros((size, size), np.float32), "filaments")


def render_lobes(spec: Spec) -> Maps:
    p = spec.params
    size = SIZE
    seed = p.get("seed", 15)
    blobs = lobes(size, seed, p.get("cells", 6), p.get("softness", 0.3))
    bubbles = scattered_shapes(size, p.get("bubbles", 14), 0.025, seed + 3)
    height = np.clip(blobs * 0.8 + bubbles * 0.2, 0, 1)
    albedo = ramp(height, spec.palette)
    albedo = np.clip(albedo + bubbles[..., None] * 0.08, 0, 1)
    roughness = np.clip(p.get("rough", 0.22) + bubbles * 0.1 + (1 - blobs) * 0.2, 0.05, 0.8)
    return Maps(np.clip(albedo, 0, 1), normal_from_height(height, spec.normal_strength), roughness, height,
                ao_from_height(height, 0.4), np.full((size, size), spec.metallic, np.float32),
                np.zeros((size, size, 3), np.float32), np.full((size, size), spec.transmission, np.float32),
                np.full((size, size), spec.absorption, np.float32), "lobes")


def render_liquid(spec: Spec) -> Maps:
    p = spec.params
    size = SIZE
    seed = p.get("seed", 16)
    waves = fbm(size, p.get("wave_x", 4), p.get("wave_y", 8), octaves=3, seed=seed)
    waves = tones_step(waves, 0.5, p.get("width", 0.16))
    field = fbm(size, 3, 3, octaves=3, seed=seed + 3)
    ripples = warp(waves, field, p.get("warp", 0.05))
    height = np.clip(ripples * 0.4, 0, 1)
    albedo = ramp(ripples, spec.palette)
    if p.get("crust", False):
        crust = fbm(size, 7, 7, octaves=4, seed=seed + 7)
        cracks = gradient_edge(crust, 9.0)
        glow = smoothstep(0.18, 0.45, cracks)
        albedo = np.where(glow[..., None] > 0.5, np.array([1.0, 0.35, 0.02], np.float32), albedo * 0.35)
        emissive = glow[..., None] * np.array(spec.emissive, np.float32)
        roughness = np.clip(0.35 + 0.5 * crust, 0.2, 0.95)
    else:
        emissive = np.zeros((size, size, 3), np.float32)
        roughness = np.clip(p.get("rough", 0.12) + 0.08 * ripples, 0.03, 0.4)
    return Maps(np.clip(albedo, 0, 1), normal_from_height(height, spec.normal_strength), roughness, height,
                ao_from_height(height, 0.2), np.full((size, size), spec.metallic, np.float32),
                emissive.astype(np.float32), np.full((size, size), spec.transmission, np.float32),
                np.full((size, size), spec.absorption, np.float32), "liquid")


def render_masonry(spec: Spec) -> Maps:
    p = spec.params
    size = SIZE
    seed = p.get("seed", 17)
    height, mask = bricks(size, p.get("rows", 10), p.get("columns", 3), row_offset=0.55,
                          mortar=p.get("mortar", 0.05), bevel=0.04, seed=seed, corner=0.1)
    grain = fbm(size, 32, 32, octaves=3, seed=seed + 3)
    height = np.clip(height * 0.9 + grain * 0.1, 0, 1)
    albedo = ramp(height, spec.palette)
    albedo *= (0.85 + 0.3 * grain[..., None])
    mortar_dark = smoothstep(0.3, 0.0, height)
    albedo = np.clip(albedo * (1.0 - 0.25 * mortar_dark[..., None]), 0, 1)
    roughness = np.clip(0.65 + 0.2 * grain + 0.1 * mortar_dark, 0.3, 0.99)
    return Maps(np.clip(albedo, 0, 1), normal_from_height(height, spec.normal_strength), roughness, height,
                ao_from_height(height, 0.8), np.full((size, size), spec.metallic, np.float32),
                np.zeros((size, size, 3), np.float32), np.full((size, size), 1.0, np.float32),
                np.zeros((size, size), np.float32), "masonry")


def render_glass(spec: Spec) -> Maps:
    p = spec.params
    size = SIZE
    seed = p.get("seed", 18)
    smudges = fbm(size, 8, 8, octaves=3, seed=seed)
    height = np.zeros((size, size), np.float32)
    albedo = ramp(0.4 + 0.2 * smudges, spec.palette)
    albedo = np.clip(albedo * (0.92 + 0.12 * smudges[..., None]), 0, 1)
    roughness = np.full((size, size), p.get("rough", 0.06), np.float32)
    normal = np.broadcast_to(np.array([0.5, 0.5, 1.0], np.float32), (size, size, 3)).copy()
    return Maps(np.clip(albedo, 0, 1), normal, roughness, height,
                np.ones((size, size), np.float32), np.full((size, size), spec.metallic, np.float32),
                np.zeros((size, size, 3), np.float32), np.full((size, size), spec.transmission, np.float32),
                np.full((size, size), spec.absorption, np.float32), "glass")


RENDERERS: dict[str, Callable[[Spec], Maps]] = {
    "sediment": render_sediment,
    "jointed": render_jointed,
    "granular": render_granular,
    "breccia": render_breccia,
    "folded": render_folded,
    "vesicular": render_vesicular,
    "glassy": render_glassy,
    "evaporite": render_evaporite,
    "vein": render_vein,
    "native_metal": render_native_metal,
    "crust": render_crust,
    "crystal": render_crystal,
    "ice": render_ice,
    "dirt": render_dirt,
    "filaments": render_filaments,
    "lobes": render_lobes,
    "liquid": render_liquid,
    "masonry": render_masonry,
    "glass": render_glass,
}


# ------------------------------------------------------------------
# output
# ------------------------------------------------------------------

def save_srgb(path: Path, rgb: np.ndarray) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    data = np.clip(np.rint(rgb * 255.0), 0, 255).astype(np.uint8)
    Image.fromarray(data, "RGB").save(path)


def save_linear(path: Path, gray: np.ndarray) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    data = np.clip(np.rint(gray * 255.0), 0, 255).astype(np.uint8)
    metadata = PngImagePlugin.PngInfo()
    metadata.add(b"gAMA", (100_000).to_bytes(4, "big"))
    Image.fromarray(data, "L").save(path, pnginfo=metadata)


def save_rgba_linear(path: Path, rgba: np.ndarray) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    data = np.clip(np.rint(rgba * 255.0), 0, 255).astype(np.uint8)
    metadata = PngImagePlugin.PngInfo()
    metadata.add(b"gAMA", (100_000).to_bytes(4, "big"))
    Image.fromarray(data, "RGBA").save(path, pnginfo=metadata)


def generate(spec: Spec) -> dict:
    renderer = RENDERERS[spec.family]
    maps = renderer(spec)
    target = OUT / spec.id
    target.mkdir(parents=True, exist_ok=True)
    save_srgb(target / f"{spec.id}_albedo.png", maps.albedo)
    save_srgb(target / f"{spec.id}_normal.png", maps.normal)
    save_linear(target / f"{spec.id}_roughness.png", maps.roughness)
    save_linear(target / f"{spec.id}_height.png", maps.height)
    save_linear(target / f"{spec.id}_ao.png", maps.ao)
    save_linear(target / f"{spec.id}_metallic.png", maps.metallic)
    emissive = np.clip(maps.emissive, 0, 1)
    save_srgb(target / f"{spec.id}_emissive.png", emissive)
    save_linear(target / f"{spec.id}_transmittance.png", maps.transmittance)
    save_linear(target / f"{spec.id}_absorption.png", maps.absorption)
    record = {
        "id": spec.id,
        "family": spec.family,
        "palette": spec.palette,
        "params": spec.params,
        "metallic": spec.metallic,
        "emissive": spec.emissive,
        "emissive_strength": spec.emissive_strength,
        "transmission": spec.transmission,
        "absorption": spec.absorption,
        "normal_strength": spec.normal_strength,
        "representation": spec.representation,
        "notes": spec.notes,
    }
    (target / "material.json").write_text(json.dumps(record, indent=2) + "\n")
    return record


SPECS: list[Spec] = [
    Spec("sandstone", "sediment", [(0.0, (0.20, 0.11, 0.05)), (0.35, (0.56, 0.34, 0.14)),
                                    (0.7, (0.76, 0.54, 0.26)), (1.0, (0.90, 0.74, 0.48))],
         {"seed": 11, "beds_x": 2, "beds_y": 18, "lam_x": 8, "lam_y": 48, "lam_width": 0.12,
          "grain": 0.14, "rough": 0.82, "speckle": 0.05}, normal_strength=5.0),
    Spec("limestone", "sediment", [(0.0, (0.32, 0.30, 0.26)), (0.45, (0.66, 0.62, 0.54)),
                                     (0.8, (0.84, 0.80, 0.70)), (1.0, (0.93, 0.90, 0.82))],
         {"seed": 12, "beds_x": 2, "beds_y": 10, "lam_x": 6, "lam_y": 30, "lam_width": 0.08,
          "grain": 0.18, "relief": 0.7, "rough": 0.78, "speckle": 0.08}, normal_strength=4.0),
    Spec("shale", "sediment", [(0.0, (0.08, 0.10, 0.12)), (0.4, (0.24, 0.28, 0.32)),
                                 (0.75, (0.42, 0.47, 0.52)), (1.0, (0.62, 0.66, 0.70))],
         {"seed": 13, "beds_x": 3, "beds_y": 40, "lam_x": 14, "lam_y": 64, "lam_width": 0.2,
          "grain": 0.06, "rough": 0.72, "relief": 1.1}, normal_strength=7.0),
    Spec("chalk", "sediment", [(0.0, (0.62, 0.60, 0.55)), (0.5, (0.82, 0.80, 0.75)),
                                 (1.0, (0.96, 0.95, 0.92))],
         {"seed": 14, "beds_x": 2, "beds_y": 8, "lam_x": 4, "lam_y": 20, "lam_width": 0.05,
          "grain": 0.08, "relief": 0.25, "rough": 0.88, "rough_var": 0.16, "speckle": 0.03},
         normal_strength=2.5),
    Spec("basalt", "jointed", [(0.0, (0.03, 0.04, 0.05)), (0.5, (0.12, 0.14, 0.17)),
                                 (0.85, (0.24, 0.27, 0.31)), (1.0, (0.38, 0.41, 0.45))],
         {"seed": 15, "columns": 7, "rows": 4, "joint_gain": 14, "joint_depth": 0.55,
          "rough": 0.7}, normal_strength=7.0),
    Spec("bedrock", "jointed", [(0.0, (0.08, 0.07, 0.06)), (0.45, (0.25, 0.23, 0.20)),
                                 (0.8, (0.45, 0.42, 0.37)), (1.0, (0.62, 0.58, 0.52))],
         {"seed": 16, "columns": 4, "rows": 3, "joint_gain": 7, "joint_depth": 0.3,
          "rough": 0.8}, normal_strength=5.0),
    Spec("gneiss", "folded", [(0.0, (0.12, 0.08, 0.14)), (0.3, (0.72, 0.52, 0.46)),
                                (0.6, (0.88, 0.84, 0.76)), (1.0, (0.28, 0.22, 0.28))],
         {"seed": 17, "bands": 3, "bands_y": 26, "angle": 22, "fold": 0.35,
          "rough": 0.58}, normal_strength=5.0),
    Spec("granite", "granular", [(0.0, (0.08, 0.07, 0.07)), (0.35, (0.34, 0.30, 0.28)),
                                   (0.62, (0.72, 0.66, 0.60)), (0.8, (0.86, 0.62, 0.56)),
                                   (1.0, (0.92, 0.90, 0.86))],
         {"seed": 18, "grains": 28, "rough": 0.62}, normal_strength=3.5),
    Spec("pumice", "vesicular", [(0.0, (0.16, 0.14, 0.12)), (0.5, (0.52, 0.48, 0.42)),
                                   (0.85, (0.78, 0.74, 0.66)), (1.0, (0.90, 0.87, 0.80))],
         {"seed": 19, "holes": 12, "holes_y": 16, "soft": 2.5, "rough": 0.9},
         normal_strength=7.0),
    Spec("obsidian", "glassy", [(0.0, (0.01, 0.01, 0.02)), (0.55, (0.05, 0.04, 0.08)),
                                  (0.8, (0.18, 0.12, 0.26)), (1.0, (0.48, 0.40, 0.62))],
         {"seed": 20, "scars": 7, "radius": 0.18, "rough": 0.12}, normal_strength=6.0),
    Spec("salt", "evaporite", [(0.0, (0.55, 0.48, 0.48)), (0.55, (0.86, 0.78, 0.76)),
                                 (0.85, (0.95, 0.90, 0.88)), (1.0, (1.0, 0.97, 0.94))],
         {"seed": 21, "cells": 10, "steps": 4, "rough": 0.3}, normal_strength=5.0,
         transmission=0.8, absorption=0.1),
    Spec("copper_ore", "vein", [(0.0, (0.06, 0.05, 0.04)), (0.5, (0.22, 0.18, 0.14)),
                                  (0.8, (0.40, 0.34, 0.26)), (1.0, (0.58, 0.50, 0.42))],
         {"seed": 22, "veins": 3}, metallic=1.0, normal_strength=5.0),
    Spec("iron", "native_metal", [(0.0, (0.08, 0.09, 0.11)), (0.45, (0.30, 0.33, 0.38)),
                                    (0.8, (0.52, 0.56, 0.62)), (1.0, (0.76, 0.80, 0.86))],
         {"seed": 23, "facets": 18}, metallic=1.0, normal_strength=5.0),
    Spec("sulfur", "crust", [(0.0, (0.28, 0.18, 0.02)), (0.45, (0.72, 0.56, 0.08)),
                               (0.8, (0.92, 0.82, 0.20)), (1.0, (1.0, 0.95, 0.48))],
         {"seed": 24, "rough": 0.86}, normal_strength=4.0),
    Spec("rust", "crust", [(0.0, (0.10, 0.04, 0.02)), (0.35, (0.40, 0.14, 0.05)),
                             (0.7, (0.70, 0.32, 0.09)), (1.0, (0.90, 0.62, 0.30))],
         {"seed": 25, "rough": 0.92, "scales": 20, "scale_radius": 0.075}, normal_strength=5.0,
         notes="Authored goethite/hematite crust with overlapping oxide scales."),
    Spec("breccia", "breccia", [(0.0, (0.28, 0.25, 0.22)), (0.35, (0.50, 0.45, 0.38)),
                                 (0.7, (0.70, 0.62, 0.50)), (1.0, (0.86, 0.78, 0.64))],
         {"seed": 55, "clasts": 24, "clast_radius": 0.09, "chips": 42, "chip_radius": 0.04, "rough": 0.78},
         normal_strength=4.5, notes="Authored angular fault breccia in natural cement."),
    Spec("tuff", "vesicular", [(0.0, (0.30, 0.28, 0.24)), (0.45, (0.55, 0.52, 0.46)),
                                (0.75, (0.75, 0.70, 0.62)), (1.0, (0.90, 0.86, 0.78))],
         {"seed": 56, "holes": 22, "holes_y": 38, "soft": 1.1, "rough": 0.86, "rough_var": 0.16},
         normal_strength=3.5, notes="Authored welded ash-flow tuff with flattened pumice lenses."),
    Spec("crystal", "crystal", [(0.0, (0.12, 0.08, 0.16)), (0.45, (0.44, 0.22, 0.62)),
                                  (0.75, (0.72, 0.48, 0.88)), (1.0, (0.92, 0.82, 1.0))],
         {"seed": 26, "pockets": 4, "pocket_radius": 0.22, "gem_rough": 0.18, "host_rough": 0.82},
         emissive=(0.55, 0.20, 0.95), emissive_strength=0.35, normal_strength=6.0,
         transmission=0.7, absorption=0.15),
    Spec("ice", "ice", [(0.0, (0.28, 0.48, 0.62)), (0.45, (0.55, 0.74, 0.86)),
                          (0.75, (0.76, 0.88, 0.95)), (1.0, (0.94, 0.98, 1.0))],
         {"seed": 27, "bubbles": 24, "rough": 0.16}, normal_strength=2.5,
         transmission=0.85, absorption=0.08),
    Spec("dirt", "dirt", [(0.0, (0.05, 0.03, 0.02)), (0.4, (0.20, 0.12, 0.07)),
                            (0.75, (0.38, 0.25, 0.14)), (1.0, (0.55, 0.40, 0.24))],
         {"seed": 28, "roots": 10, "rough": 0.95}, normal_strength=4.0),
    Spec("algae", "filaments", [(0.0, (0.02, 0.08, 0.04)), (0.4, (0.10, 0.28, 0.12)),
                                  (0.75, (0.28, 0.52, 0.18)), (1.0, (0.52, 0.72, 0.30))],
         {"seed": 29, "strands": 26}, normal_strength=3.0),
    Spec("slime", "lobes", [(0.0, (0.04, 0.12, 0.06)), (0.4, (0.16, 0.42, 0.18)),
                              (0.75, (0.36, 0.66, 0.28)), (1.0, (0.64, 0.86, 0.42))],
         {"seed": 30, "cells": 6, "bubbles": 18, "rough": 0.22}, normal_strength=3.0,
         transmission=0.85, absorption=0.2),
    Spec("water", "liquid", [(0.0, (0.02, 0.16, 0.38)), (0.45, (0.08, 0.38, 0.70)),
                               (0.75, (0.28, 0.62, 0.90)), (1.0, (0.70, 0.90, 1.0))],
         {"seed": 31, "wave_x": 4, "wave_y": 8, "rough": 0.1}, normal_strength=2.0,
         transmission=0.95, absorption=0.05, representation="particle"),
    Spec("magma", "liquid", [(0.0, (0.03, 0.02, 0.02)), (0.45, (0.12, 0.06, 0.04)),
                               (0.7, (0.55, 0.12, 0.02)), (1.0, (1.0, 0.55, 0.05))],
         {"seed": 32, "wave_x": 6, "wave_y": 10, "crust": True},
         emissive=(1.0, 0.35, 0.02), emissive_strength=1.0, normal_strength=4.0,
         representation="particle"),
    Spec("masonry", "masonry", [(0.0, (0.18, 0.12, 0.08)), (0.4, (0.46, 0.38, 0.26)),
                                  (0.75, (0.68, 0.60, 0.44)), (1.0, (0.84, 0.78, 0.62))],
         {"seed": 33, "rows": 10, "columns": 3, "mortar": 0.05}, normal_strength=5.0),
    Spec("glass", "glass", [(0.0, (0.28, 0.55, 0.62)), (0.5, (0.48, 0.74, 0.78)),
                             (1.0, (0.70, 0.90, 0.92))],
         {"seed": 34, "rough": 0.06, "relief": 0.03}, normal_strength=1.5,
         transmission=0.95, absorption=0.05),
    Spec("uranium_ore", "crystal", [(0.0, (0.04, 0.04, 0.03)), (0.45, (0.18, 0.18, 0.12)),
                                      (0.7, (0.44, 0.52, 0.12)), (1.0, (0.78, 0.88, 0.22))],
         {"seed": 35, "pockets": 5, "pocket_radius": 0.16, "gem_rough": 0.5, "host_rough": 0.8},
         metallic=1.0, emissive=(0.45, 0.95, 0.15), emissive_strength=0.4, normal_strength=5.0),
    Spec("anhydrite", "evaporite", [(0.0, (0.30, 0.32, 0.38)), (0.45, (0.55, 0.57, 0.62)),
                                     (0.8, (0.75, 0.75, 0.78)), (1.0, (0.90, 0.89, 0.88))],
         {"seed": 41, "cells": 6, "steps": 5, "rough": 0.58, "joint": 0.15}, normal_strength=3.0,
         notes="Authored massive evaporite with pale cleavage steps."),
    Spec("calcite", "evaporite", [(0.0, (0.55, 0.50, 0.40)), (0.45, (0.78, 0.72, 0.58)),
                                   (0.75, (0.92, 0.88, 0.78)), (1.0, (0.98, 0.96, 0.90))],
         {"seed": 42, "cells": 8, "steps": 4, "rough": 0.30, "joint": 0.12, "stretch_y": 0.7}, normal_strength=3.0,
         notes="Authored milky calcite with rhombohedral cleavage."),
    Spec("gypsum", "sediment", [(0.0, (0.55, 0.50, 0.42)), (0.4, (0.78, 0.74, 0.64)),
                                 (0.75, (0.92, 0.90, 0.82)), (1.0, (0.99, 0.98, 0.94))],
         {"seed": 43, "beds_x": 2, "beds_y": 18, "lam_x": 12, "lam_y": 48, "lam_width": 0.10,
          "grain": 0.12, "rough": 0.55}, normal_strength=2.5,
         notes="Authored satin-spar gypsum with fibrous bundles."),
    Spec("aluminum", "granular", [(0.0, (0.25, 0.16, 0.10)), (0.35, (0.55, 0.30, 0.14)),
                                   (0.7, (0.78, 0.52, 0.28)), (1.0, (0.92, 0.78, 0.55))],
         {"seed": 44, "grains": 36, "rough": 0.82}, normal_strength=3.0,
         notes="Authored bauxite pisolitic ore, not scrap aluminium."),
    Spec("copper", "vein", [(0.0, (0.06, 0.07, 0.06)), (0.5, (0.18, 0.20, 0.17)),
                             (0.8, (0.35, 0.30, 0.22)), (1.0, (0.55, 0.45, 0.30))],
         {"seed": 45, "veins": 4, "metal_color": [0.72, 0.25, 0.12]}, metallic=1.0, normal_strength=5.0,
         notes="Authored native copper in dark basalt."),
    Spec("iron_ore", "folded", [(0.0, (0.08, 0.07, 0.07)), (0.4, (0.30, 0.18, 0.14)),
                                 (0.7, (0.55, 0.32, 0.22)), (1.0, (0.78, 0.60, 0.45))],
         {"seed": 46, "bands": 4, "bands_y": 22, "angle": 15, "fold": 0.2, "rough": 0.6},
         metallic=0.3, normal_strength=4.0,
         notes="Authored hematite-rich banded iron formation."),
    Spec("wolframite", "vein", [(0.0, (0.25, 0.25, 0.24)), (0.5, (0.55, 0.55, 0.52)),
                                 (0.8, (0.78, 0.77, 0.72)), (1.0, (0.92, 0.90, 0.84))],
         {"seed": 47, "veins": 5, "metal_color": [0.10, 0.08, 0.07], "vein_width": 0.012, "metal_lo": 0.50, "metal_hi": 0.80}, metallic=0.7, normal_strength=5.0,
         notes="Authored bladed wolframite in vein quartz."),
    Spec("autunite", "crystal", [(0.0, (0.35, 0.32, 0.25)), (0.5, (0.60, 0.55, 0.42)),
                                  (0.8, (0.80, 0.72, 0.52)), (1.0, (0.95, 0.85, 0.45))],
         {"seed": 48, "pockets": 6, "pocket_radius": 0.16, "gem_rough": 0.3, "host_rough": 0.65, "sides": 4},
         normal_strength=3.0, notes="Authored tabular autunite clusters on buff host."),
    Spec("diamond", "crystal", [(0.0, (0.04, 0.05, 0.06)), (0.5, (0.12, 0.13, 0.15)),
                                 (0.8, (0.30, 0.32, 0.35)), (1.0, (0.85, 0.90, 0.95))],
         {"seed": 49, "pockets": 4, "pocket_radius": 0.12, "gem_rough": 0.15, "host_rough": 0.72, "sides": 4},
         normal_strength=5.0, notes="Authored rough octahedra in kimberlite."),
    Spec("emerald", "crystal", [(0.0, (0.04, 0.06, 0.05)), (0.5, (0.10, 0.16, 0.12)),
                                 (0.8, (0.12, 0.40, 0.20)), (1.0, (0.30, 0.85, 0.45))],
         {"seed": 50, "pockets": 5, "pocket_radius": 0.15, "gem_rough": 0.25, "host_rough": 0.68, "sides": 6},
         normal_strength=5.0, notes="Authored hexagonal beryl prisms in mica schist."),
    Spec("fluorite", "crystal", [(0.0, (0.10, 0.09, 0.12)), (0.5, (0.30, 0.26, 0.38)),
                                  (0.8, (0.55, 0.42, 0.75)), (1.0, (0.80, 0.65, 0.95))],
         {"seed": 51, "pockets": 6, "pocket_radius": 0.14, "gem_rough": 0.2, "host_rough": 0.7, "sides": 4},
         normal_strength=5.0, notes="Authored zoned fluorite cubes on pale matrix."),
    Spec("ruby", "crystal", [(0.0, (0.30, 0.25, 0.22)), (0.5, (0.60, 0.45, 0.40)),
                              (0.8, (0.75, 0.15, 0.18)), (1.0, (0.95, 0.35, 0.38))],
         {"seed": 52, "pockets": 5, "pocket_radius": 0.14, "gem_rough": 0.3, "host_rough": 0.7, "sides": 6},
         normal_strength=5.0, notes="Authored uncut ruby corundum in marble."),
    Spec("salt", "evaporite", [(0.0, (0.55, 0.55, 0.55)), (0.5, (0.85, 0.85, 0.85)),
                                (0.85, (0.95, 0.95, 0.94)), (1.0, (1.0, 1.0, 1.0))],
         {"seed": 53, "cells": 10, "steps": 3, "rough": 0.30, "joint": 0.05}, normal_strength=5.0,
         notes="Authored hopper halite with stepped square terraces."),
    Spec("polluted_ice", "ice", [(0.0, (0.25, 0.35, 0.38)), (0.4, (0.45, 0.60, 0.60)),
                                  (0.7, (0.60, 0.70, 0.67)), (1.0, (0.85, 0.90, 0.86))],
         {"seed": 54, "bubbles": 24, "rough": 0.2, "sediment": 0.30, "sediment_color": [0.40, 0.38, 0.28]},
         normal_strength=2.5,
         transmission=0.8, absorption=0.2,
         notes="Authored sediment-bearing ice with suspended inclusions."),
]


def main() -> int:
    import argparse
    parser = argparse.ArgumentParser()
    parser.add_argument("--only", default="", help="comma-separated material ids")
    args = parser.parse_args()
    only = {item.strip() for item in args.only.split(",") if item.strip()}
    OUT.mkdir(parents=True, exist_ok=True)
    manifest = []
    for spec in SPECS:
        if only and spec.id not in only:
            continue
        record = generate(spec)
        manifest.append(record)
        print(f"{spec.id:14s} {spec.family:12s} -> {OUT / spec.id}")
    (OUT / "manifest.json").write_text(json.dumps(manifest, indent=2) + "\n")
    print(f"generated {len(SPECS)} materials")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
