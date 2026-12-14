"""Classify enclosed sample gaps without treating optical transmission as a hole."""
import csv
import gzip
import hashlib
from pathlib import Path
import sys

import numpy as np
from PIL import Image, ImageDraw

materials = {53: 'sand', 62: 'water', 75: 'magma', 80: 'clay', 57: 'snow'}


def enclosed(body):
    image = Image.fromarray(np.pad(body.astype('uint8'), 1)).copy()
    ImageDraw.floodfill(image, (0, 0), 2)
    assert image.getpixel((0, 0)) == 2
    return np.asarray(image)[1:-1, 1:-1] == 0


def small_gaps(mask):
    """Keep 4-connected components of at most four quarter-footprints."""
    small = mask.copy()
    for y, x in zip(*np.nonzero(mask)):
        if not small[y, x]:
            continue
        todo = [(y, x)]
        component = set(todo)
        while todo:
            i, j = todo.pop()
            for site in ((i-1, j), (i+1, j), (i, j-1), (i, j+1)):
                if mask[site] and site not in component:
                    component.add(site)
                    todo.append(site)
        if len(component) > 4:
            for site in component:
                small[site] = False
    return small


def quarter_peak(values, quadrant):
    """Bilinear extrema on a clipped rectangle are attained at its corners."""
    dx = (1 - (quadrant & 1)) * .5
    dy = (1 - (quadrant >> 1)) * .5
    a, b, c, d = values.astype(float).T
    return np.maximum.reduce([((1-x)*a + x*b)*(1-y) + ((1-x)*c + x*d)*y
                              for x in (dx, dx+.5) for y in (dy, dy+.5)])


def load(folder, tick, m):
    base = str(folder / f'stage{m}')
    lines = Path(base+'.txt').read_text().splitlines()
    assert list(map(int, lines[0].split()[:3])) == [tick, m, 12416]
    fields = []
    for i, line in enumerate(lines[1:]):
        width, height, pitch = map(int, line.split())
        assert pitch == width * (8 if i else 4)
        fields.append(np.memmap(base+str(i), dtype='e' if i else 'I', mode='r').reshape(height, width, -1))
    labels, raw, filtered, hdr = fields
    h, w = labels.shape[:2]
    oh, ow = hdr.shape[:2]
    assert (oh, ow) == (720//(1+m%3), 1920//(1+m%3))
    native = np.memmap(base+'.samples', dtype='f', mode='r').reshape(h, w, 4, 16)
    phase = int(native[50, 50, 0, 3])
    assert phase == (3 if m < 3 else 0)
    resolve = None
    if m < 3:
        resolve = np.fromfile(base+'.resolve', 'f').reshape(oh, ow, 4)
        assert np.isfinite(resolve).all() and np.isin(resolve[..., 0], [0, 1, 2, 3]).all()
    # Unshift the native samples onto their actual fixed-grid footprints.
    # At 1x each group of four quarters shares the same final output.
    scale = 1 if m < 3 else 2
    y = np.arange(oh*scale)[:, None] + (phase >> 1)
    x = np.arange(ow*scale)[None, :] + (phase & 1)
    guard = int(m < 3)
    samples = native[y//2+guard, x//2+guard, 2*(y%2)+x%2]
    assert np.all(samples[..., 3] == phase) and np.isfinite(samples).all()
    assert np.isfinite(hdr).all()
    rows = np.fromfile(base+'.rows', 'f').reshape(-1, 6)
    conic = np.fromfile(base+'.conic', 'e').reshape(-1, 3)
    assert len(rows) == len(conic) == 12416
    return samples, labels[..., 0], raw[..., 3], filtered[..., 3], hdr, rows, conic, phase, scale, resolve


def measure(data, key, table, gaps, changed):
    s, labels, raw, filtered, hdr, rows, conic, phase, scale, resolve = data
    # Single-plane, disjoint basins. Project world coordinates by fitting the
    # known packed centres to their selected texels (only for coarse ROIs).
    yy, xx = np.nonzero(labels)
    pts = rows[labels[yy, xx] >> 12, :2] * 3
    ax, bx = np.polyfit(pts[:, 0], xx, 1)
    ay, by = np.polyfit(pts[:, 1], yy, 1)
    sx = (s[0, :, 0] + .75 - .5*(s[0, :, 2].astype(int) & 1) - bx) / ax
    sy = (s[:, 0, 1] + .75 - .5*(s[:, 0, 2].astype(int) >> 1) - by) / ay
    assert np.all(np.diff(sx) > 0) and np.all(np.diff(sy) < 0)
    identity = rows[:, 3].view('I') & 4095
    sha = hashlib.sha256(rows.tobytes()).hexdigest()
    for i, (material, name) in enumerate(materials.items()):
        x0, x1 = np.searchsorted(sx, [31+120*i, 129+120*i])
        y0, y1 = np.searchsorted(-sy, [-113, -31])
        roi = s[y0:y1, x0:x1]
        body = roi[..., 4] > 0
        visible = roi[..., 11] > 0
        assert body.any()
        missing = enclosed(body)
        empty = enclosed(visible)
        # Check both geometric and final pre-resolve gaps; retain the
        # original quarter and HDR RGB, not an averaged diagnostic code.
        pin = small_gaps(missing)
        leak = small_gaps(empty)
        route = resolve[y0:y1, x0:x1] if resolve is not None else np.zeros_like(roi[..., :4])
        fixed = route[..., 0] == 1
        lost = fixed & visible & (route[..., 1] == 0)
        fallback = (route[..., 0] == 3) & visible
        y, x = np.nonzero(missing | empty | lost)
        rec = roi[y, x]
        u, v = rec[:, 0].astype(int), rec[:, 1].astype(int)
        taps = (v[:, None]+[0, 0, 1, 1], u[:, None]+[0, 1, 0, 1])
        q = rec[:, 2].astype(int)
        r, f = quarter_peak(raw[taps], q), quarter_peak(filtered[taps], q)
        selected = ((labels[taps] & 4095) == material).any(1)
        cause = np.select([lost[y, x], ~selected, (r <= 5/28) & (f <= 5/28), f <= 5/28, rec[:, 4] == 0,
                           rec[:, 15] > 0, rec[:, 7] > 0, rec[:, 14] > 0, rec[:, 6] > 0],
                          ['resolve', 'no_label', 'density', 'filter', 'clip', 'no_share', 'depth', 'shade', 'reconstruct'],
                          default='visible')
        for j, (py, px) in enumerate(zip(y+y0, x+x0)):
            gaps.writerow([*key, name, px, py, cause[j], int(missing[y[j], x[j]]), int(empty[y[j], x[j]]),
                           int(pin[y[j], x[j]]), int(leak[y[j], x[j]]), r[j], f[j], *rec[j],
                           *route[y[j], x[j]], *hdr[py//scale, px//scale, :3]])
        # Protected open wake below the top water bar. Require independent
        # particle clearance, and check marker as well as body at every scale.
        air = (abs(sy[y0:y1, None]-72) < 1.5) & (abs(sx[None, x0:x1]-184) < 1.5)
        clearance = np.linalg.norm(rows[:, :2]*3 - [184, 72], axis=1).min()
        table.writerow([*key, name, phase, sha, changed[identity == material].sum(), body.sum(),
                        missing.sum(), empty.sum(), pin.sum(), leak.sum(), (pin & visible).sum(),
                        (missing & visible).sum(), (roi[..., 7] > 0).sum(),
                        (roi[..., 6] > 0).sum(), air.sum(), (air & (body | visible)).sum(), round(clearance, 3),
                        (fixed & visible).sum(), fallback.sum(), *[(cause == c).sum() for c in causes]])


causes = ['no_label', 'density', 'filter', 'clip', 'no_share', 'depth', 'shade', 'reconstruct', 'resolve', 'visible']
def analyze(stream, detail, pairs):
    table, gaps = [csv.writer(f, lineterminator='\n') for f in (stream, detail)]
    header = ['tick', 'P', 'MSAA', 'trial', 'material']
    table.writerow(header + ['phase', 'sha256', 'changed_conics', 'body', 'body_gaps', 'visible_gaps',
                             'pin', 'leak', 'pin_rescued', 'rescued', 'depth_rejections', 'rejected_shares',
                             'air', 'air_hit', 'clearance', 'fixed_visible', 'fallback_visible'] + causes)
    gaps.writerow(header + ' x y cause body_gap visible_gap pin leak raw_max filtered_max cell_x cell_y quadrant phase area marker rejected depth_loss opaque nearest marker_alpha alpha owner marker_id invalid no_share route resolved_area foreground transmitted R G B'.split())
    for pair in pairs:
        tick, a, b = pair.split(':')
        for m in range(6):
            left, right = [load(Path(folder), int(tick), m) for folder in (a, b)]
            assert left[5].tobytes() == right[5].tobytes(), (tick, m, 'unmatched rows')
            changed = (left[6] != right[6]).any(1)
            for name, data in zip('AB', (left, right)):
                measure(data, [tick, m%3+1, 4 if m < 3 else 1, name], table, gaps, changed)


if __name__ == '__main__':
    with open('stage.csv', 'w') as stream, gzip.open('gaps.csv.gz', 'wt') as detail:
        analyze(stream, detail, sys.argv[1:])
