"""Split equal-mass kinetic energy into cell-local means and residuals."""
import csv
import re
import sys
from pathlib import Path

import numpy as np


def partition(points, velocities, width):
    values = []
    for offset in ((0, 0), (0, 0.5), (0.5, 0), (0.5, 0.5)):
        cells = np.floor(points / width + offset).astype(int)
        _, labels, counts = np.unique(cells, axis=0, return_inverse=True, return_counts=True)
        means = np.column_stack([np.bincount(labels.ravel(), weights=u) / counts for u in velocities.T])
        values.append(np.sum(counts * (means * means).sum(1)) / len(points))
    return np.mean(values)


writer = csv.writer(sys.stdout, lineterminator="\n")
writer.writerow(["run", "tick", "detached", "hole", "largest", "bridge", "rms", "mean_y",
                 "span_95_x", "bulk_1", "bulk_2", "bulk_4", "bulk_8", "residual_2"])
for directory in map(Path, sys.argv[1:]):
    records = (directory / "run.log").read_text()
    for tick in (90, 178, 179, 180, 181, 182, 360, 660):
        match = re.search(fr"tick={tick} material=water occupied=\d+ detached=(\d+) void=(\S+) largest=(\S+) bridge=(\S+)", records)
        rows = np.fromfile(directory / f"lab_water_tick_{tick:04d}.pprbasin", dtype="<f4", offset=52).reshape(3072, 24)
        points = rows[:, :2].astype(float) - (155, 35)
        velocities = rows[:, 2:4].astype(float) * 160
        energy = np.mean((velocities * velocities).sum(1))
        bulk = [partition(points, velocities, width) for width in (1, 2, 4, 8)]
        span = np.diff(np.percentile(points[:, 0], (2.5, 97.5)))[0]
        writer.writerow([directory.name, tick, *match.groups(), *np.round(
            [np.sqrt(energy), points[:, 1].mean(), span, *bulk, energy - bulk[1]], 5)])
