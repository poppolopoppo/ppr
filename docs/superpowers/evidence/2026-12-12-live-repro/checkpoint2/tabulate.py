"""Reproduce the exact-tick sweep tables from each five-pool output directory."""
import csv
from pathlib import Path
import re
import subprocess
import sys

dest = Path(__file__).parent
directories = list(map(Path, sys.argv[1:]))
for script, filename in [("measure.py", "sweep.csv"), ("energy.py", "energy.csv")]:
    with (dest / filename).open("w") as stream:
        subprocess.run([sys.executable, dest / script, *directories], stdout=stream, check=True)

with (dest / "sweep.csv").open() as stream:
    rows = {(r["run"], r["snapshot"]): r for r in csv.DictReader(stream)}
with (dest / "energy.csv").open() as stream:
    energy = {(r["run"], int(r["tick"])): r for r in csv.DictReader(stream)}

with (dest / "screen.csv").open("w") as stream:
    writer = csv.writer(stream, lineterminator="\n")
    writer.writerow(["run", "water_void4", "water_void1", "detached", "peak", "gap4", "rms",
                     "water_eligible", "magma_void4", "magma_void1", "thin3480", "magma_eligible", "leaf"])
    for folder in directories:
        assert len(list(folder.glob("lab_*.pprbasin"))) == 50
        name = folder.name
        water = rows[name, "lab_water_tick_0180"]
        magma = rows[name, "lab_magma_tick_0180"]
        late = rows[name, "lab_magma_tick_3480"]
        impact = energy[name, 180]
        peak = max(float(energy[name, t]["largest"]) for t in range(178, 183))
        log = (folder / "run.log").read_text()
        match = re.search(r"tick=180 material=magma occupied=(\d+) detached=\d+ void=(\S+)", log)
        occupied, void = match.groups()
        # Both interpretations of the requested water target, plus existing gates.
        eligible = (max(float(water["void"]), float(impact["hole"])) <= 20
                    and int(impact["detached"]) <= 50 and peak <= 3.75
                    and float(impact["bridge"]) < 416.5
                    and int(re.search(r"tick=180 material=water occupied=(\d+)", log)[1]) >= 2795)
        m_ok = float(magma["void"]) < 23.875 and float(void) < 21.5 and int(occupied) >= 2734
        writer.writerow([name, water["void"], impact["hole"], impact["detached"], peak, water["gap"],
                         impact["rms"], eligible, magma["void"], void, late["thin"], m_ok,
                         "FAIL" if "assert failed" in log else "PASS"])
