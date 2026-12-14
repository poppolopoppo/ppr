"""Compare saved pachinko states, including void shape and connected strands."""
import csv
import hashlib
from pathlib import Path
import sys

import numpy as np

here = Path(__file__).resolve().parent
sys.path.insert(0, str(here.parent))
from measure import measure, probes


def components(points):
    remaining = set(points)
    while remaining:
        group = [remaining.pop()]
        for x, y in group:
            for i in range(x-1, x+2):
                for j in range(y-1, y+2):
                    if (i, j) in remaining:
                        remaining.remove((i, j))
                        group.append((i, j))
        yield group


def openings(points):
    sizes, thin = [], []
    for phase in ((0, 0), (0, .5), (.5, 0), (.5, .5)):
        mask = probes(points, phase, return_holes=True)
        areas = []
        for group in components(zip(*np.nonzero(mask))):
            areas.append(len(group))
            span = np.ptp(group, axis=0).max() + 1
            if span >= 6 and len(group) <= 2 * span:
                thin.append(len(group))
        sizes.append(max(areas, default=0))
    return sum(sizes)/16, len(thin), sum(thin)/16


def strands(points):
    # Same second moment and 0.75-cell graph as distribution_metrics.py.
    edges = {}
    for i, point in enumerate(points):
        x, y = (points - point).T
        r2 = x*x + y*y
        local = (r2 > 0) & (r2 < 0.75**2)
        if abs(((x[local] + 1j*y[local])**2).sum()) > .9 * r2[local].sum():
            edges[i] = np.flatnonzero(local)
    remaining = set(edges)
    groups = []
    while remaining:
        group = [remaining.pop()]
        for i in group:
            for j in edges[i]:
                if j in remaining:
                    remaining.remove(j)
                    group.append(j)
        if len(group) >= 4:
            groups.append(len(group))
    return len(edges), len(groups), sum(groups), max(groups, default=0)


energy = '--energy' in sys.argv
out = here.parent/'energy' if energy else here
gold = {} if energy else {name: digest for digest, name in (line.split() for line in (here.parent/'distribution.sha256').read_text().splitlines())}
with (out/'impact.csv').open('w') as stream, (out/'hashes.csv').open('w') as hashes:
    w, h = [csv.writer(f, lineterminator='\n') for f in (stream, hashes)]
    w.writerow('material tick side void vertical_gap close thin rms largest thin_void_count thin_void_area linear groups members longest'.split())
    h.writerow(['file', 'A', 'B'])
    for material in ('water', 'magma', 'sand', 'clay', 'snow'):
        for tick in (0, 90, 180, 360, 660, 3480):
            name = f'lab_{material}_tick_{tick:04d}.pprbasin'
            paths = [Path(folder)/name for folder in sys.argv[1:3]]
            a, b = [hashlib.sha256(p.read_bytes()).hexdigest() for p in paths]
            if not energy:
                assert a == gold[name]
            h.writerow([name, a, b])
            if material not in ('water', 'magma') or not tick:
                assert a == b
            if material not in ('water', 'magma'):
                continue
            for side, path in zip('AB', paths):
                p = np.fromfile(path, '<f4', offset=52).reshape(-1, 24)[:, :2]
                p = p - [155 if material == 'water' else 275, 35]
                m = measure(path)
                w.writerow([material, tick, side, m[1], m[2], m[4], m[6], m[7], *openings(p), *strands(p)])

if energy:
    with (out/'clearance.csv').open('w') as stream:
        writer = csv.writer(stream, lineterminator='\n')
        writer.writerow(['tick', 'side', 'center_y', 'min_to_square_cells', 'disk_hits'])
        for tick in (0, 90, 180, 360, 660, 3480):
            for side, folder in zip('AB', sys.argv[1:3]):
                points = np.concatenate([np.fromfile(Path(folder)/f'lab_{name}_tick_{tick:04d}.pprbasin',
                                                     '<f4', offset=52).reshape(-1, 24)[:, :2]
                                         for name in ('water', 'magma', 'sand', 'clay', 'snow')]) - 3
                for y in (72, 78):
                    distance = np.linalg.norm(np.maximum(abs(points - [184, y]) - 1.5, 0), axis=1)
                    hits = (distance <= np.sqrt(.25/np.pi)).sum()
                    writer.writerow([tick, side, y, round(distance.min(), 5), hits])
                    assert not hits
