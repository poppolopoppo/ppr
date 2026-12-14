"""Summarize fixed-quadrant A/B, retaining per-material CSV and compressed gap records."""
from collections import Counter
import csv
import gzip

rows = list(csv.DictReader(open("stage.csv")))
assert len(rows) == 180
groups = {}
for r in rows:
    key = tuple(r[k] for k in ("tick", "P", "MSAA", "trial"))
    groups.setdefault(key, []).append(r)

with gzip.open("gaps.csv.gz", "rt") as file:
    detail = Counter()
    for r in csv.DictReader(file):
        if r["trial"] == "A" and r["pin"] == "1":
            detail[r["material"], r["cause"]] += 1
print("Baseline body pin samples by stage:", detail)

for key, group in groups.items():
    assert len(group) == 5 and len({r["sha256"] for r in group}) == 1
    assert sum(int(r["air"]) for r in group) > 0
    assert all(int(r["air_hit"]) == 0 and float(r["clearance"]) > 4 for r in group)

for key, a in groups.items():
    if key[-1] != "A":
        continue
    b = groups[(*key[:3], "B")]
    assert a[0]["sha256"] == b[0]["sha256"]
    print(*key[:3], *(f"{sum(int(r[col]) for r in a)}/{sum(int(r[col]) for r in b)}"
                      for col in ("pin", "leak", "body_gaps")), a[0]["phase"], b[0]["phase"])

for tick in ("180", "660", "3480"):
    match = [r for r in rows if r["tick"] == tick]
    assert len({r["sha256"] for r in match}) == 1
    print(tick, "packed", match[0]["sha256"], "changed by material",
          {r["material"]: r["changed_conics"] for r in match[:5]})
print("air witnesses A+B", sum(int(r["air"]) for r in rows))
