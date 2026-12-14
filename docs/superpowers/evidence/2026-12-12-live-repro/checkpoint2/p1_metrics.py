"""Decode the x1 RGBA16F layer read back as floats, never rounding averaged source bits."""
import csv
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFont


def enclosed(mask):
    # Fill exterior with diagonal access, matching the eight-connected probe convention.
    air = ~mask
    exterior = np.zeros_like(air)
    exterior[0] = exterior[-1] = True
    exterior[:, 0] = exterior[:, -1] = True
    exterior &= air
    while True:
        vertical = exterior.copy()
        vertical[:-1] |= exterior[1:]
        vertical[1:] |= exterior[:-1]
        spread = vertical.copy()
        spread[:, :-1] |= vertical[:, 1:]
        spread[:, 1:] |= vertical[:, :-1]
        spread &= air
        if np.array_equal(spread, exterior):
            return air & ~spread
        exterior = spread


writer = csv.writer(sys.stdout, lineterminator="\n")
writer.writerow(["run", "snapshot", "gt", "gt_zero", "near", "source_nonzero",
                 "fractional_source", "gt_enclosed", "source_enclosed", "max_conic",
                 "gt_zero_conic", "nonzero_source_zero_conic", "max_source"])
for directory in map(Path, sys.argv[1:]):
    records = sorted(directory.glob("*.rgba"))
    assert len(records) in (6, 10)
    image = Image.new("RGB", (640, len(records) * 400), "#141e29")
    draw = ImageDraw.Draw(image)
    for i, record in enumerate(records):
        data = np.fromfile(record, "<f4").reshape((360, 640, 4))
        assert np.isfinite(data).all()
        density, theta, source, conic = data.transpose(2, 0, 1)
        assert theta.min() > 0 and theta.min() == theta.max() and source.min() >= 0
        gt = density * 4 > theta
        visible = source > 0
        assert gt.any() and visible.any()
        none = gt & ~visible
        near = abs(density * 4 - theta) <= 0.002
        holes = enclosed(gt)
        missing = enclosed(visible)
        writer.writerow([directory.name, record.stem, gt.sum(), none.sum(), near.sum(),
                         visible.sum(), (source != np.round(source)).sum(), holes.sum(),
                         missing.sum(), conic.max(), (gt & (conic == 0)).sum(),
                         (visible & (conic == 0)).sum(), source.max()])
        pixels = np.zeros((360, 640, 3), dtype=np.uint8)
        pixels[gt] = (95, 190, 245) if "water" in record.name else (250, 161, 80)
        pixels[holes] = (116, 49, 73)
        pixels[none] = (255, 0, 255)
        draw.text((10, i * 400 + 4), directory.name + " " + record.stem,
                  font=ImageFont.truetype("DejaVuSans.ttf", 22))
        image.paste(Image.fromarray(pixels), (0, i * 400 + 40))
    image.save(directory / "density.png")
