"""Reproduce the two paired reports, then track the 1x field's original voids."""
from collections import defaultdict
import csv
import gzip
from pathlib import Path
import subprocess
import sys

here = Path(__file__).resolve().parent
sys.path.insert(0, str(here.parent))
from contributions import load, materials, np
from PIL import Image, ImageDraw

root = Path(sys.argv[1]).resolve()
baseline = dict(zip((180, 660, 3480), map(Path, sys.argv[2:5]), strict=True))


def components(points):
    remaining = set(points)
    while remaining:
        group = [remaining.pop()]
        for x, y in group:
            for other in ((x-1, y), (x+1, y), (x, y-1), (x, y+1)):
                if other in remaining:
                    remaining.remove(other)
                    group.append(other)
        yield group


def span(group):
    x, y = zip(*group)
    return max(max(x)-min(x), max(y)-min(y)) + 1


masks = defaultdict(set)
for scale in (2, 4):
    out = here / f'{scale}x'
    out.mkdir(exist_ok=True)
    if '--analyze-only' not in sys.argv:
        pairs = [f'{t}:{a.resolve()}:{root}/{scale}-{t}' for t, a in baseline.items()]
        subprocess.run([sys.executable, '-B', here.parent / 'core_report.py', *pairs], cwd=out, check=True)

    with gzip.open(out / 'gaps.csv.gz', 'rt') as stream:
        for r in csv.DictReader(stream):
            if r['visible_gap'] == '1':
                key = (int(r['tick']), int(r['P']), int(r['MSAA']), r['material'])
                n = scale if r['trial'] == 'B' else 1
                masks[key, n].add((int(r['x']), int(r['y'])))

sheet = Image.new('RGB', (3*480, 3*360))
draw = ImageDraw.Draw(sheet)
with (here / 'openings.csv').open('w') as stream:
    writer = csv.writer(stream, lineterminator='\n')
    writer.writerow('tick P MSAA material field largest largest_cells2 original_largest_still_empty thin thin_samples thin_still_empty thin_closed thin_split'.split())
    for tick, folder in baseline.items():
        for mode in range(6):
            p, ms = mode % 3 + 1, 4 if mode < 3 else 1
            pitch = 2 * float((folder / f'stage{mode}.txt').read_text().splitlines()[0].split()[3])
            alpha = {n: load(root / f'{n}-{tick}', tick, mode)[0][..., 11] for n in (2, 4)}
            for name in materials.values():
                key = tick, p, ms, name
                groups = sorted(components(masks[key, 1]), key=lambda g: (-len(g), min(g)))
                largest = groups[0] if groups else []
                # Mean width proxy = area / longest axis span, in world cells.
                thin = [g for g in groups if span(g) >= 3*pitch and len(g) <= span(g)*pitch]
                if mode == 0 and name == 'sand':
                    # Matched 120x80 quarter-sample crops around the original largest void.
                    xs, ys = zip(*largest)
                    x0, y0 = (min(xs)+max(xs))//2 - 60, (min(ys)+max(ys))//2 - 40
                    for col, n in enumerate((1, 2, 4)):
                        field = load(folder, tick, mode)[0][..., 11] if n == 1 else alpha[n]
                        crop = field[y0:y0+80, x0:x0+120]
                        rgb = np.repeat(np.uint8(255*np.clip(crop, 0, 1))[..., None], 3, axis=2)
                        for x, y in largest:
                            if x0 <= x < x0+120 and y0 <= y < y0+80:
                                rgb[y-y0, x-x0] = (23, 80, 160) if field[y, x] == 0 else (255, 170, 0)
                        left, top = col*480, list(baseline).index(tick)*360
                        draw.text((left+8, top+8), f'Tick {tick} | P1 4x MSAA | field {n}x', fill='white')
                        sheet.paste(Image.fromarray(rgb).resize((480, 320), Image.Resampling.NEAREST), (left, top+30))
                for n in (1, 2, 4):
                    area = max(map(len, components(masks[key, n])), default=0)
                    def empty(group):
                        return [(x, y) for x, y in group if n == 1 or alpha[n][y, x] == 0]

                    residual = [empty(g) for g in thin]
                    writer.writerow([*key, n, area, round(area/pitch**2, 3), len(empty(largest)),
                                     len(thin), sum(map(len, thin)), sum(map(len, residual)),
                                     sum(not g for g in residual),
                                     sum(len(list(components(g))) > 1 for g in residual)])
sheet.save(here / 'largest.png')
