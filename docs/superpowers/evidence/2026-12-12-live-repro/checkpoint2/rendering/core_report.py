"""Pair exact lab captures by tick and native footprint. Run in a fresh evidence directory."""
import csv
import gzip
from pathlib import Path
import sys

import numpy as np
from PIL import Image, ImageDraw
from contributions import analyze, load, materials

pairs = sys.argv[1:]
assert [int(p.split(':')[0]) for p in pairs] == [180, 660, 3480]
with open('stage.csv', 'w') as stream, gzip.open('gaps.csv.gz', 'wt') as details:
    analyze(stream, details, pairs)

with gzip.open('gaps.csv.gz', 'rt') as details:
    pins = {}
    for r in csv.DictReader(details):
        if r['pin'] == '1' and r['trial'] == 'A':
            key = tuple(int(r[k]) for k in ('tick', 'P', 'MSAA'))
            pins.setdefault(key, []).append((int(r['y']), int(r['x'])))

with open('stage.csv') as stream:
    records = list(csv.DictReader(stream))
assert len(records) == 180
assert all(int(r['air_hit']) == 0 and float(r['clearance']) > 4 for r in records)
assert all(int(r['air']) > 0 for r in records if r['material'] == 'water')

with open('delta.csv', 'w') as stream:
    writer = csv.writer(stream, lineterminator='\n')
    writer.writerow('tick P MSAA gains losses new_body new_visible lost_visible pins_reached pins_covered sand water magma clay snow'.split())
    for pair in pairs:
        t, left, right = pair.split(':')
        tick = int(t)
        for mode in range(6):
            p, msaa = mode % 3 + 1, 4 if mode < 3 else 1
            a, b = [load(Path(folder), tick, mode) for folder in (left, right)]
            for i in (1, 2, 3, 5, 6):
                assert a[i].tobytes() == b[i].tobytes(), (tick, mode, i)
            before, after = a[0], b[0]
            assert np.array_equal(before[..., :4], after[..., :4])
            gain = after[..., 4] - before[..., 4]
            new_body = (before[..., 4] == 0) & (after[..., 4] > 0)
            visible = (before[..., 11] == 0) & (after[..., 11] > 0)
            lost = (before[..., 11] > 0) & (after[..., 11] == 0)
            y, x = np.array(pins[tick, p, msaa]).T
            writer.writerow([tick, p, msaa, (gain > 1e-5).sum(), (gain < -1e-5).sum(), new_body.sum(),
                             visible.sum(), lost.sum(), new_body[y, x].sum(), (after[y, x, 4] >= .99).sum(),
                             *[(after[gain > 1e-5, 12] == k).sum() for k in materials]])

            # Use identical display mapping for both HDR buffers. The last row
            # shows body change before shading, independent of history.
            if p == 1:
                sheet = Image.new("RGB", (1920, 9*348))
                draw = ImageDraw.Draw(sheet)
            def display(hdr):
                rgb = np.maximum(0., hdr[..., :3].astype(float))
                return (rgb / (1 + rgb))**(1/2.2)

            delta = np.stack([np.maximum(-gain, 0), np.maximum(gain, 0), visible], axis=-1)
            if msaa == 1:
                h, w = a[4].shape[:2]
                delta = delta.reshape(h, 2, w, 2, 3).mean(axis=(1, 3))
            for j, (pixels, title) in enumerate([(display(a[4]), 'A original'), (display(b[4]), 'B inner envelope'),
                                                (delta * 8, 'body x8: green gain, red loss, blue new visibility')]):
                top = (3*(p-1)+j)*348
                draw.text((8, top+4), f'tick {tick} | P{p} {msaa}x | {title}', fill='white')
                image = Image.fromarray(np.uint8(255*np.clip(pixels, 0, 1)))
                image = image.resize((1920, 720), Image.Resampling.NEAREST)
                sheet.paste(image.crop((0, 330, 1920, 650)), (0, top+24))
            if p == 3:
                sheet.save(f'P123-{tick}-{msaa}x.png')
