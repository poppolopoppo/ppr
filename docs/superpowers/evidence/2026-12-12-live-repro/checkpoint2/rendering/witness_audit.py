"""Audit trial changes against every packed row, independently of the GPU search window."""
import csv
import sys
from pathlib import Path

import numpy as np


def axes(folder):
    a = np.fromfile(folder / "stage0.conic", "<f2").reshape(-1, 3).astype(float)
    return np.linalg.eigvalsh(a[:, [0, 1, 1, 2]].reshape(-1, 2, 2))


def audit(a, b):
    rows = np.fromfile(a / "stage0.rows", "<f4").reshape(-1, 6)
    assert rows.tobytes() == (b / "stage0.rows").read_bytes()
    before, after = axes(a), axes(b)
    changed = (before != after).any(1)
    assert np.all(after[:, 0] > 0) and np.max(abs(before[:, 0] - after[:, 0])) < .001
    assert np.all(after[changed, 1] < before[changed, 1])
    assert np.all(after[changed, 1] > .999)
    role = rows[:, 3].view("<u4") & 65535
    p = rows[:, :2].astype(float) * 3
    for material, name in [(53, "sand"), (62, "water"), (75, "magma"), (80, "clay"), (57, "snow")]:
        candidates = np.flatnonzero(((role & 4095) == material) & (before[:, 1] > 1.002))
        local = full = 0
        for i in candidates:
            dx, dy = (p - p[i]).T
            near = dx*dx + dy*dy <= .25
            eligible = (role == role[i]) & (rows[:, 2] == rows[i, 2])
            if (near & ~eligible).any():
                assert not changed[i]
                continue
            dirs = [near & (u > 2*abs(v)) for u, v in ((dx, dy), (-dx, dy), (dy, dx), (-dy, dx))]
            window = slice(max(0, i-128), i+129)
            found = all(d[window].any() for d in dirs)
            assert not changed[i] or found
            local += found
            full += all(d.any() for d in dirs)
        yield name, len(candidates), local, full, int(changed[role % 4096 == material].sum())


writer = csv.writer(sys.stdout, lineterminator="\n")
writer.writerow(["tick", "material", "transverse_gt_1_002", "window_witness", "all_rows_witness", "gpu_changed"])
for pair in sys.argv[1:]:
    tick, left, right = pair.split(":")
    for result in audit(Path(left), Path(right)):
        writer.writerow([tick, *result])
