#!/usr/bin/env python3
"""Predeclare and measure P4 dirt landmarks in the frozen P=1 Frontier crops.

Requires NumPy and Pillow. The declaration reads only the height-off image and
authored ARH. The measurement uses final display samples, not linear or
phase-tagged Stage-A samples.
"""

import argparse
import hashlib
import itertools
import json
import math
from pathlib import Path

import numpy as np
from PIL import Image


RADIUS = 10
ARMS = ("flat-zero", "normal-only", "height-only", "combined")


def rgb(path):
    with Image.open(path) as image:
        return np.asarray(image.convert("RGB"), dtype=np.float64)


def luma(image):
    return image @ [0.2126, 0.7152, 0.0722]


def bounds(roi, width, height):
    return [math.ceil(fraction * extent) for fraction, extent in zip(roi, (width, height) * 2, strict=True)]


def wrap_linear(image, u, v):
    height, width = image.shape
    px, py = u * width - 0.5, v * height - 0.5
    x, y = math.floor(px), math.floor(py)
    fx, fy = px - x, py - y
    a, b = image[y % height, x % width], image[y % height, (x + 1) % width]
    c, d = image[(y + 1) % height, x % width], image[(y + 1) % height, (x + 1) % width]
    return (1 - fy) * ((1 - fx) * a + fx * b) + fy * ((1 - fx) * c + fx * d)


def patch_translation(x, y):
    mask = 0xffffffff
    h = (((x & 0xffff) * 0x9e3779b9) ^ ((y & 0xffff) * 0x85ebca6b)) & mask
    h = ((h ^ (h >> 16)) * 0x7feb352d) & mask
    h = ((h ^ (h >> 15)) * 0x846ca68b) & mask
    h ^= h >> 16
    return (h & 0xffff) / 65536, (h >> 16) / 65536


def dirt_b(image, px, py, pose, height):
    # The close-up pitch is < one source texel per reconstructed pixel,
    # so the corrected gradients clamp the Vulkan sampler to native mip 0.
    pitch = pose["pitch"]
    u = (pose["eye"][0] + (px + 0.5) * pitch) / 2.0
    v = (pose["eye"][1] + (height - py - 0.5) * pitch) / 2.0
    lx, ly = u - v * 0.577350270, v * 1.154700538
    x, y = math.floor(lx), math.floor(ly)
    fx, fy = lx - x, ly - y
    if fx + fy <= 1:
        patches = ((x, y, 1 - fx - fy), (x + 1, y, fx), (x, y + 1, fy))
    else:
        patches = ((x + 1, y + 1, fx + fy - 1), (x, y + 1, 1 - fx), (x + 1, y, 1 - fy))

    total = 0.0
    for x, y, weight in patches:
        dx, dy = patch_translation(x, y)
        total += weight * wrap_linear(image, u % 1 + dx, v % 1 + dy)
    return total


def predict(source, x, y, pose, height):
    # Solve for the apparent location: target + lookup(target) = source point.
    direction = np.array([-0.6, 0.8]) * 0.05 / pose["pitch"]
    point = np.array([x, y])
    shift = np.zeros(2)
    for _ in range(16):
        b = dirt_b(source, *(point + shift), pose, height)
        next_shift = (b - 0.5) * direction
        if np.linalg.norm(shift - next_shift) < 0.001:
            return next_shift, b
        shift = next_shift
    return None


def declare(args):
    pose = json.loads(args.pose.read_text())
    if pose["material"] != "material_dirt" or pose["pitch"] != 0.003:
        raise ValueError("expected the prescribed close-up of Frontier dirt at 0.003 m/pixel")
    prior = luma(rgb(args.reference))
    with Image.open(args.arh) as image:
        source = np.asarray(image.getchannel("B"), dtype=np.float64) / 255
    height, width = prior.shape
    dy, dx = np.gradient(prior)
    landmarks = {}
    for key, roi in pose["rois"].items():
        x0, y0, x1, y1 = bounds(roi, width, height)
        candidates = []
        for y in range(y0 + 22, y1 - 22, 3):
            for x in range(x0 + 22, x1 - 22, 3):
                prediction = predict(source, x, y, pose, height)
                if prediction is None:
                    continue
                shift, b = prediction
                if not 1.4 <= np.linalg.norm(shift) <= 5.0:
                    continue
                patch = np.s_[y - 6:y + 7, x - 6:x + 7]
                gradients = np.vstack([dx[patch].ravel(), dy[patch].ravel()])
                corner = np.linalg.eigvalsh(gradients @ gradients.T)[0]
                if np.percentile(prior[patch], 5) < 25:
                    continue
                local_b = [dirt_b(source, x + ox, y + oy, pose, height)
                           for ox, oy in itertools.product((-4, 0, 4), repeat=2)]
                score = float(corner) / (1 + 40 * (max(local_b) - min(local_b)))
                candidates.append((score, x, y, shift.tolist(), float(b)))
        if not candidates:
            raise ValueError(f"{key}: no trackable height-off landmark in the requested ROI")
        _, x, y, shift, b = max(candidates)
        landmarks[key] = {"reference_xy": [x, y], "predicted_xy_shift_px": shift, "predicted_b": b}
    report = {"pose": pose, "reference_sha256": hashlib.sha256(args.reference.read_bytes()).hexdigest(),
              "arh_sha256": hashlib.sha256(args.arh.read_bytes()).hexdigest(), "landmarks": landmarks}
    with args.output.open("x") as f:
        json.dump(report, f, indent=2)
        f.write("\n")


def measure_shift(reference, target, x, y):
    ys, xs = np.mgrid[y - RADIUS:y + RADIUS + 1, x - RADIUS:x + RADIUS + 1]
    design = np.stack([np.ones(xs.shape), xs - x, ys - y], axis=-1).reshape(-1, 3)

    def normalize(patch):
        values = patch.ravel()
        trend = design @ np.linalg.lstsq(design, values, rcond=None)[0]
        values = values - trend
        return values / max(np.linalg.norm(values), 1e-9)

    template = normalize(reference[ys, xs])

    def score(ox, oy):
        ix, iy = math.floor(ox), math.floor(oy)
        fx, fy = ox - ix, oy - iy
        xp, yp = xs + ix, ys + iy
        patch = (1 - fy) * ((1 - fx) * target[yp, xp] + fx * target[yp, xp + 1])
        patch += fy * ((1 - fx) * target[yp + 1, xp] + fx * target[yp + 1, xp + 1])
        return float(template @ normalize(patch)), float(ox), float(oy)

    maximum = max(score(dx, dy) for dx, dy in itertools.product(range(-9, 10), repeat=2))
    _, cx, cy = maximum
    maximum = max(score(cx + dx / 10, cy + dy / 10) for dx, dy in itertools.product(range(-8, 9), repeat=2))
    return maximum


def measure(args):
    declaration = json.loads(args.declaration.read_text())
    scenes = {arm: rgb(args.capture / arm / "surface-isolation.png") for arm in ARMS}
    ready = [json.loads((args.capture / arm / "profile/ready.json").read_text()) for arm in ARMS]
    for key in ("camera", "extents", "settings", "tick", "accepted_scene_frames"):
        if not all(state[key] == ready[0][key] for state in ready):
            raise ValueError(f"capture variants disagree on {key}")
    results = {}
    height, width, _ = scenes["flat-zero"].shape
    for key, landmark in declaration["landmarks"].items():
        box = bounds(declaration["pose"]["rois"][key], width, height)
        x0, y0, x1, y1 = box
        layers = {arm: shot[y0:y1, x0:x1] for arm, shot in scenes.items()}
        x, y = landmark["reference_xy"]
        score, dx, dy = measure_shift(luma(scenes["flat-zero"]), luma(scenes["height-only"]), x, y)
        shift = np.array([dx, dy])
        magnitude = float(np.linalg.norm(shift))
        vector_error = float(np.linalg.norm(shift - landmark["predicted_xy_shift_px"]))
        pairs = {}
        for a, b in itertools.combinations(ARMS, 2):
            delta = layers[b] - layers[a]
            pairs[f"{a}:{b}"] = [float(np.sqrt(np.mean(delta**2))), int(np.max(np.abs(delta)))]
        results[key] = {**landmark, "bounds": box, "display_xy_shift_px": shift.tolist(),
                        "magnitude_px": magnitude, "prediction_error_px": vector_error, "correlation": score,
                        "numerical_gate": magnitude >= 1.0 and vector_error <= 0.5 and score >= 0.9,
                        "rgb_rms_and_max_code": pairs}
    report = {"camera": ready[0]["camera"], "source": "final display; not phase-tagged linear readback",
              "results": results}
    text = json.dumps(report, indent=2) + "\n"
    args.output.write_text(text)
    print(text, end="")
    return 0 if all(r["numerical_gate"] for r in results.values()) else 1


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    modes = parser.add_subparsers(dest="command", required=True)
    preflight = modes.add_parser("declare")
    for field in ("pose", "reference", "arh", "output"):
        preflight.add_argument(f"--{field}", type=Path, required=True)
    compare = modes.add_parser("measure")
    for field in ("declaration", "capture", "output"):
        compare.add_argument(f"--{field}", type=Path, required=True)
    args = parser.parse_args()
    return declare(args) if args.command == "declare" else measure(args)


if __name__ == "__main__":
    raise SystemExit(main())
