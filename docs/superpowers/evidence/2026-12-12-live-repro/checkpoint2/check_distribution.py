"""Verify the comparison on fresh Linux Vulkan snapshots and P1 readbacks."""
import csv
from hashlib import sha256
from pathlib import Path
import sys

evidence = Path(__file__).parent
root = Path(sys.argv[1])
off = root / "verified-before"
retained = root / "verified-after"
candidate = root / "cp2-dist/0.001_0.9_1.0"
probe = root / "cp2-dist-check"
reference = (probe / off.name / "fork.bin").read_bytes()
assert reference

for directory in (off, retained, candidate):
    replay = probe / directory.name
    assert (replay / "fork.bin").read_bytes() == reference
    snapshots = sorted(directory.glob("lab_*.pprbasin"))
    assert len(snapshots) == 50
    for snapshot in snapshots:
        assert snapshot.read_bytes() == (replay / snapshot.name).read_bytes(), snapshot
        if directory == candidate and snapshot.name.startswith("lab_water_"):
            assert snapshot.read_bytes() == (retained / snapshot.name).read_bytes(), snapshot
print("Matching production fork bytes:", len(reference), sha256(reference).hexdigest())
print("50/50 repeated files per run; all water snapshots identical to limiter only")

with (evidence / "late.csv").open() as stream:
    rows = {(r["run"], r["snapshot"]): r for r in csv.DictReader(stream)}
for tick in range(3420, 3541, 30):
    snapshot = f"lab_magma_tick_{tick:04}"
    for name in (off.name, retained.name, candidate.name):
        data = (probe / name / (snapshot + ".pprbasin")).read_bytes()[52:]
        assert sha256(data).hexdigest() == rows[name, snapshot]["sha256"]
    for metric in ("thin", "chains4"):
        counts = [int(rows[d.name, snapshot][metric]) for d in (off, retained, candidate)]
        assert counts[2] < min(counts[:2]), (tick, metric, counts)
print("Thin and chain counts below both references at all five late ticks")

with (evidence / "distribution-p1.csv").open() as stream:
    records = {(r["run"], r["snapshot"]): r for r in csv.DictReader(stream)}
for mode in ("native", "isotropic", "settled"):
    for material in ("water", "magma"):
        for tick in (90, 180, 360, 660, 3480):
            snapshot = f"lab_{material}_tick_{tick:04}"
            frames = []
            for directory in (retained, candidate):
                run = f"{directory.name}-{mode}"
                row = records[run, snapshot]
                assert int(row["gt"]) > 0 and int(row["gt_zero"]) == int(row["gt_zero_conic"]) == 0
                frames.append((root / "dist-p1" / run / (snapshot + ".rgba")).read_bytes())
            if material == "water":
                assert frames[0] == frames[1], (mode, tick)
print("60 P1 frames with no zero-source or zero-conic crossings; all 15 water images identical")
