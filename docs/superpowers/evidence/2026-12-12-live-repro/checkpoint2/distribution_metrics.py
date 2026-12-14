"""Join the established probes with observed attachment and connected linear neighbourhoods."""
import csv
from pathlib import Path
import re
import subprocess
import sys

import numpy as np

dest = Path(__file__).parent
directories = list(map(Path, sys.argv[1:]))
base = {folder.name: folder for folder in directories}
assert len(base) == len(directories)


def strands(path):
    p = np.fromfile(path, "<f4", offset=52).reshape(3072, 24)[:, :2].astype(float)
    contrast = []
    neighbours = []
    for block in np.array_split(p, 32):
        x, y = (block[:, None, :] - p).transpose(2, 0, 1)
        r2 = x*x + y*y
        inside = (r2 > 0) & (r2 < 0.75**2)
        contrast.extend(abs((inside * (x + 1j*y)**2).sum(1)) / np.maximum((inside*r2).sum(1), 1e-10))
        neighbours.extend(map(np.flatnonzero, inside))

    # Same contrast threshold as thin, without the <=2 neighbours restriction:
    # a stripe can also have many closely packed, almost collinear neighbours.
    linear = set(np.flatnonzero(np.array(contrast) > 0.9))
    count = len(linear)
    lengths = []
    while linear:
        component = [linear.pop()]
        for i in component:
            for j in neighbours[i]:
                if j in linear:
                    linear.remove(j)
                    component.append(j)
        lengths.append(len(component))
    return count, sum(n >= 4 for n in lengths), sum(n for n in lengths if n >= 4), max(lengths, default=0)


with (dest / ("late.csv" if (directories[0] / "fork.bin").exists() else "distribution.csv")).open("w") as out:
    process = subprocess.Popen([sys.executable, dest / "measure.py", *directories], stdout=subprocess.PIPE, text=True)
    reader = csv.DictReader(process.stdout)
    fields = [*reader.fieldnames, "detached", "void1", "largest1", "linear", "chains4", "chain_rows", "longest"]
    writer = csv.DictWriter(out, fields, lineterminator="\n")
    writer.writeheader()
    for row in reader:
        directory = base[row["run"]]
        _, material, _, number = row["snapshot"].split("_")
        tick = int(number)
        records = (directory / "run.log").read_text()
        match = re.search(fr"tick={tick} material={material} occupied=\d+ detached=(\d+) void=(\S+) largest=(\S+)", records)
        row["detached"], row["void1"], row["largest1"] = match.groups()
        if material == "magma" and (tick in [90, 180, 360, 660] or tick >= 3420):
            row["linear"], row["chains4"], row["chain_rows"], row["longest"] = strands(directory / (row["snapshot"] + ".pprbasin"))
        writer.writerow(row)
    assert process.wait() == 0
