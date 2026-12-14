"""Recompute the four-phase and neighbourhood measures from headless rows."""
import csv
import hashlib
import sys
from pathlib import Path

import numpy as np


def probes(points, phase, return_holes=False):
    grid = np.zeros((212, 212), bool)
    centers = points * 2 + 4 - phase
    for corner in ((0, 0), (0, 1), (1, 0), (1, 1)):
        cells = np.floor(centers) + corner
        inside = ((cells - centers) ** 2).sum(1) <= 0.75**2
        x, y = cells[inside].astype(int).T
        grid[y, x] = True

    # Vertical spans include both open and enclosed gaps. Omit stair columns.
    gaps = 0
    for x in range(grid.shape[1]):
        col = (x - 4 + phase[0]) / 2
        if 17 <= col <= 23 or 28 <= col <= 36 or 41 <= col <= 47:
            continue
        spans = np.diff(np.where(grid[:, x])[0])
        gaps += sum(spans[spans > 4] - 1)

    # Eight-connected exterior flood. Match live probes: terrain counts as
    # empty, so a closed wake containing a stair can dominate this measure.
    lo, hi = np.where(grid)[0][[0, -1]]
    air = ~grid[lo - 1 : hi + 2]
    exterior = np.zeros_like(air)
    exterior[0] = exterior[-1] = True
    exterior[:, 0] = exterior[:, -1] = True
    while True:
        vertical = exterior.copy()
        vertical[1:] |= exterior[:-1]
        vertical[:-1] |= exterior[1:]
        expanded = vertical.copy()
        expanded[:, 1:] |= vertical[:, :-1]
        expanded[:, :-1] |= vertical[:, 1:]
        expanded &= air
        if np.array_equal(expanded, exterior):
            if return_holes:
                return air & ~exterior
            return (air & ~exterior).sum() / 4, gaps / 4, grid.sum()
        exterior = expanded


def measure(path):
    rows = np.frombuffer(path.read_bytes()[52:], "<f4").reshape(3072, 24)
    points = rows[:, :2] - [155 if "water" in path.name else 275, 35]
    phases = [(0, 0), (0, 0.5), (0.5, 0), (0.5, 0.5)]
    coverage = np.mean([probes(points, p) for p in phases], axis=0)
    nearest, anisotropy, thin = [], [], []
    for block in np.array_split(points, 32):
        delta = block[:, None, :] - points
        r2 = (delta * delta).sum(2)
        nearest.extend(np.sqrt(np.partition(r2, 1)[:, 1]))
        local = (r2 < 0.75**2) & (r2 > 0)
        # Eigenvalue contrast of the local second moment, zero if isolated.
        z = (delta[:, :, 0] + 1j * delta[:, :, 1]) ** 2
        contrast = abs((local * z).sum(1)) / np.maximum((r2 * local).sum(1), 1e-10)
        anisotropy.extend(contrast)
        thin.extend((local.sum(1) <= 2) & (contrast > 0.9))
    speed = np.sqrt(np.mean((rows[:, 2:4] ** 2).sum(1))) * 160
    return [path.stem, *coverage, np.sum(np.array(nearest) < 0.25),
            round(np.mean(anisotropy), 5), np.sum(thin), round(speed, 5),
            round(rows[:, 12].mean(), 6), hashlib.sha256(rows).hexdigest()]


if __name__ == "__main__":
    writer = csv.writer(sys.stdout, lineterminator="\n")
    writer.writerow(["run", "snapshot", "void", "gap", "occupied", "close",
                     "anisotropy", "thin", "rms_m_s", "mean_J", "sha256"])
    for directory in map(Path, sys.argv[1:]):
        for snapshot in sorted(directory.glob("lab_*.pprbasin")):
            if snapshot.name.startswith(("lab_water_", "lab_magma_")):
                writer.writerow([directory.name, *measure(snapshot)])
