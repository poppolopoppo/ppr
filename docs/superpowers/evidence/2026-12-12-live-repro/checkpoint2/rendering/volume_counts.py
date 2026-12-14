"""Compare matched coordinates separately from changes in component size."""
import csv
import gzip
from collections import Counter

with gzip.open('gaps.csv.gz', 'rt') as stream:
    rows = [r for r in csv.DictReader(stream) if r['pin'] == '1' or r['leak'] == '1']
with open('stage.csv') as stream:
    stages = list(csv.DictReader(stream))
with open('delta.csv') as stream:
    deltas = list(csv.DictReader(stream))

for key in ('pin', 'leak'):
    sets = []
    for trial in 'AB':
        subset = [r for r in rows if r[key] == '1' and r['trial'] == trial]
        sets.append({tuple(r[k] for k in ('tick', 'P', 'MSAA', 'material', 'x', 'y')) for r in subset})
        print(key, trial, len(subset), Counter(r['cause'] for r in subset))
    a, b = sets
    print('left / entered small category', len(a-b), len(b-a))

def total(group, key):
    a, b = [sum(int(r[key]) for r in group if r['trial'] == t) for t in 'AB']
    return str(a) if a == b else f'{a}/{b}'

for key in ('body', 'body_gaps', 'visible_gaps', 'pin_rescued', 'fixed_visible', 'fallback_visible',
            'resolve', 'air', 'air_hit'):
    print(key, total(stages, key))
for name in ('sand', 'water', 'magma', 'clay', 'snow'):
    group = [r for r in stages if r['material'] == name]
    print(name, total(group, 'pin'), total(group, 'leak'))
for ms in ('4', '1'):
    for tick in ('180', '660', '3480'):
        print(tick, ms, *[total([r for r in stages if (r['tick'], r['MSAA'], r['P']) == (tick, ms, p)], key)
                          for key in ('pin', 'leak') for p in '123'])
print({k: sum(int(r[k]) for r in deltas) for k in list(deltas[0])[3:]})

# A shrinking component can enter the small category. Count actual gains
# against the original masks, including samples formerly connected to air.
import sys
if len(sys.argv) > 1:
    from contributions import load, np, Path
    with gzip.open('gaps.csv.gz', 'rt') as stream:
        masks = {}
        for r in csv.DictReader(stream):
            if r['trial'] == 'A' and r['visible_gap'] == '1':
                key = tuple(int(r[k]) for k in ('tick', 'P', 'MSAA'))
                masks.setdefault(key, []).append((int(r['y']), int(r['x']), int(r['leak'])))
    with open('visible.csv', 'w') as stream:
        writer = csv.writer(stream, lineterminator='\n')
        writer.writerow(['tick', 'P', 'MSAA', 'small_closed', 'larger_closed', 'outside_enclosed'])
        for pair in sys.argv[1:]:
            t, left, right = pair.split(':')
            for mode in range(6):
                key = int(t), mode % 3 + 1, 4 if mode < 3 else 1
                a, b = [load(Path(folder), int(t), mode)[0][..., 11] for folder in (left, right)]
                y, x, small = np.array(masks[key]).T
                gain = (a == 0) & (b > 0)
                inside = gain[y, x]
                writer.writerow([*key, inside[small == 1].sum(), inside[small == 0].sum(),
                                 gain.sum() - inside.sum()])
