#!/usr/bin/env python3
"""Check final-display CLI captures of the nine P5 Lighting Lab modes."""

import argparse
import hashlib
import itertools
import json
from pathlib import Path

import numpy as np
from PIL import Image


# Minimum lit pixels, minimum changed pixels, minimum populated lit RGB bins.
# Ordered as in the persisted diagnostic domain.
GATES = {
    "off": (4096, 0, 16),
    "probes": (4096, 4096, 8),
    "source": (64, 64, 2),
    "scatter": (64, 64, 2),
    "transport": (512, 512, 0),
    "sigma": (512, 512, 2),
    "ownership": (512, 512, 0),
    "occupancy": (512, 512, 0),
    "ch_ac": (256, 256, 4),
}
PALETTES = {
    "transport": ((0, 0, 0), (255, 179, 0), (203, 89, 255)),
    "ownership": ((0, 0, 0), (255, 255, 255), (0, 255, 255)),
    "occupancy": ((0, 0, 0), (255, 255, 255), (0, 255, 255)),
}
BYTE_DELTA = 4
PIXELS_PER_SIGNAL = 16


def inspect(mode, path, failures):
    with Image.open(path) as image:
        size = image.size
        # Exclude the top bar, left tools and right frame lip. Fixed for all modes.
        pixels = np.asarray(image.convert("RGB"), dtype=np.int16)[48:, 74:-8]

    lit = pixels.max(axis=2) >= BYTE_DELTA
    count = int(lit.sum())
    _, bin_counts = np.unique(pixels[lit] // BYTE_DELTA, axis=0, return_counts=True)
    populated = int((bin_counts >= PIXELS_PER_SIGNAL).sum())
    active_min, _, bins_min = GATES[mode]
    if count < active_min or populated < bins_min:
        failures.append(f"{mode}: lit={count}/{active_min}, populated RGB bins={populated}/{bins_min}")

    record = {
        "file": path.name,
        "sha256": hashlib.sha256(path.read_bytes()).hexdigest(),
        "size": size,
        "lit_pixels": count,
        "populated_lit_rgb_bins": populated,
    }
    if mode in PALETTES:
        classes = []
        for rgb in PALETTES[mode]:
            match = np.abs(pixels - rgb).max(axis=2) <= 3
            classes.append(int(match.sum()))

        required = classes[:2] if mode == "occupancy" else classes
        if sum(classes) < 0.98 * lit.size or min(required) < PIXELS_PER_SIGNAL:
            failures.append(f"{mode}: classes {classes} do not dominate the crop or a required class is absent")
        record["palette_rgb"] = PALETTES[mode]
        record["palette_pixels"] = classes
    elif mode == "ch_ac":
        s = pixels.astype(np.float32) / 255.0
        linear = np.where(s <= 0.04045, s / 12.92, ((s + 0.055) / 1.055) ** 2.4)
        # The AC heat gradient sets green to 0.35 × blue in linear light.
        heat = lit & (linear[..., 2] >= 0.01) & (np.abs(linear[..., 1] - 0.35 * linear[..., 2]) <= 0.008)
        record["heat_pixels"] = int(heat.sum())
        if record["heat_pixels"] < 128:
            failures.append(f"{mode}: only {record['heat_pixels']}/128 heat-gradient pixels")

    return record, pixels


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("captures", type=Path)
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()

    failures = []
    records = {}
    pixels = {}
    for mode in GATES:
        records[mode], pixels[mode] = inspect(mode, args.captures / f"{mode}.png", failures)
        if records[mode]["size"] != records["off"]["size"]:
            failures.append(f"{mode}: image dimensions differ from off")

    changed = {mode: {mode: 0} for mode in GATES}
    if all(image.shape == pixels["off"].shape for image in pixels.values()):
        for a, b in itertools.combinations(GATES, 2):
            count = int((np.abs(pixels[a] - pixels[b]).max(axis=2) >= BYTE_DELTA).sum())
            changed[a][b] = changed[b][a] = count
            minimum = GATES[b][1] if a == "off" else min(GATES[a][1], GATES[b][1])
            if count < minimum:
                failures.append(f"{a} vs {b}: {count}/{minimum} changed pixels")

    result = {"modes": records, "changed_pixels": changed, "failures": failures}
    args.output.write_text(json.dumps(result, indent=2) + "\n")
    for failure in failures:
        print(failure)
    return bool(failures)


if __name__ == "__main__":
    raise SystemExit(main())
