"""Screen the spatial integration rule on the same live rows, without a renderer edit.

Single material, neutral metric, orthographic, no depth/marker/temporal effects.
Classify filtered density texel centres, not rendered pixels. Sixteen by sixteen
box quadrature is a numerical reference for the same field, not ground truth air.
"""
import csv
import struct
import sys
from pathlib import Path

import numpy as np


def field(points, liquid, pitch, n):
    support = 1.5259485586443693
    radius = support * np.sqrt(.25 / np.pi)
    span = int(np.ceil(1.3106 * radius * pitch + .5))
    center = np.floor(points).astype(int)
    image = np.zeros(tuple(center.max(axis=0)[::-1] + span + 6))
    half = 2 / (1.3106 * support)
    sample = .5 + np.array([-1, 1]) / np.sqrt(12) if n == "GL2" else (np.arange(n) + .5) / n
    for i in range(-span, span + 1):
        x = center[:, 0] + i
        dx = np.abs((x[:, None, None] + sample[None, :, None] - points[:, 0, None, None]) / (pitch * radius))
        for j in range(-span, span + 1):
            y = center[:, 1] + j
            dy = np.abs((y[:, None, None] + sample[None, None, :] - points[:, 1, None, None]) / (pitch * radius))
            if liquid:
                rho = np.sqrt(dx*dx + dy*dy)
                amplitude = 10 / (7 * support**2)
            else:
                u, v = dx - .75*half, dy - .75*half
                rho = (1 - .25*half + np.minimum(np.maximum(u, v), 0)
                       + np.sqrt(np.maximum(u, 0)**2 + np.maximum(v, 0)**2))
                amplitude = .4836220099489416
            t = np.clip(3*(1-rho), 0, 1)
            np.add.at(image, (y, x), amplitude * (t*t*(3-2*t)).mean(axis=(1, 2)))
    halo = int(np.ceil(.45*pitch))
    weights = np.exp(-.5 * (np.arange(-halo, halo+1) / (.15*pitch))**2)
    for axis in (0, 1):
        image = np.apply_along_axis(np.convolve, axis, image, weights / weights.sum(), "same")
    return image


def extract(file):
    magic, version, count, _, size, _, _, _ = struct.unpack("<8s6Id", file.read_bytes()[:40])
    assert (magic, version, count, size) == (b"PPRMATTR", 2, 12288, 96)
    rows = np.fromfile(file, "<f4", count=count*24, offset=40).reshape(count, 24)
    assert (rows[:, 15] == .25).all() and (rows[:, 21] == 1).all()
    return rows[:, [0, 1, 13]]


def screen(file, rules=(2, 3, 4), reference_n=16):
    rows = np.load(file) if file.suffix == ".npy" else extract(file)
    for name, mass in [("sand", .4), ("water", .25), ("magma", .7), ("clay", .45), ("snow", .075)]:
        p = rows[rows[:, 2] == np.float32(mass), :2].astype(float)
        assert len(p) == (1536 if name in ("clay", "snow") else 3072)
        for scale in (1, 2, 3):
            pitch = 720 / (220 * 2 * scale)
            points = (p - [263, 75]) * [pitch, -pitch] + np.array([640, 360]) / (2 * scale)
            points += 6 - np.floor(points.min(axis=0))
            masks = [field(points, name in ("water", "magma"), pitch, n) > 5/28 for n in (*rules, reference_n)]
            reference = masks[-1]
            for n, mask in zip(rules, masks):
                neighbours = sum(np.roll(mask.astype(int), shift, axis)
                                 for axis in (0, 1) for shift in (-1, 1))
                pits = ~mask & (neighbours == 4)
                yield [file.stem, name, scale, n, reference.sum(), (reference & ~mask).sum(),
                       (mask & ~reference).sum(), pits.sum(), (pits & reference).sum()]


if __name__ == "__main__":
    writer = csv.writer(sys.stdout, lineterminator="\n")
    writer.writerow(["source", "material", "P", "axis_samples", "ref_positive", "miss", "extra",
                     "axial_pits", "pits_positive_in_ref"])
    for path in map(Path, sys.argv[1:]):
        writer.writerows(screen(path))
