"""Check sensitivity of enclosed magma holes to the half-cell probe origin."""
import csv
from itertools import product
from pathlib import Path
import sys

import numpy as np
from measure import probes


def largest(mask):
    remaining = set(zip(*np.nonzero(mask)))
    peak = 0
    while remaining:
        component = [remaining.pop()]
        for y, x in component:
            for other in product(range(y-1, y+2), range(x-1, x+2)):
                if other in remaining:
                    remaining.remove(other)
                    component.append(other)
        peak = max(peak, len(component))
    return peak / 4


writer = csv.writer(sys.stdout, lineterminator="\n")
writer.writerow(["run", "tick", "integer_largest", "mean_void", "mean_largest", "max_largest"])
for directory in map(Path, sys.argv[1:]):
    for tick in (90, 180, 360, 660, 3480):
        path = directory / f"lab_magma_tick_{tick:04}.pprbasin"
        points = np.fromfile(path, "<f4", offset=52).reshape(3072, 24)[:, :2] - [275, 35]
        holes = [probes(points, phase, True) for phase in product(np.arange(8) / 8, repeat=2)]
        peaks = list(map(largest, holes))
        writer.writerow([directory.name, tick, peaks[0], np.mean([h.sum() / 4 for h in holes]),
                         np.mean(peaks), max(peaks)])
