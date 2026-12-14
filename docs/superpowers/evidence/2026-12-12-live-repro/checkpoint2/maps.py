"""Plot raw row centres on equal axes. Usage: python3 maps.py BEFORE AFTER."""
from pathlib import Path
import sys

import numpy as np
from PIL import Image, ImageDraw, ImageFont

scale = 10
image = Image.new("RGB", (2000, 1490), "#0d1620")
draw = ImageDraw.Draw(image)
font = ImageFont.truetype("DejaVuSans.ttf", 22)
for column, root in enumerate(map(Path, sys.argv[1:])):
    left = 20 + column * 1000
    for material, tick, bottom, height in [
        ("water", 180, 600, 54),
        ("magma", 180, 1240, 56),
        ("magma", 3480, 1460, 13),
    ]:
        path = root / f"lab_{material}_tick_{tick:04d}.pprbasin"
        points = np.fromfile(path, dtype="<f4", offset=52).reshape(-1, 24)[:, :2]
        points = points - [155 if material == "water" else 275, 35]
        draw.text((left, bottom - height * scale - 42),
                  f"{'Before' if not column else 'After'}   /   {material}   /   tick {tick}",
                  font=font, fill="white")
        for x, y, w, h in [(0, 0, 96, 2), (0, 2, 2, height - 2),
                           (94, 2, 2, height - 2), (28, 34, 8, 2),
                           (17, 22, 6, 2), (41, 22, 6, 2)]:
            if y < height:
                draw.rectangle((left + x * scale, bottom - (y + h) * scale,
                                left + (x + w) * scale, bottom - y * scale),
                               fill="#455263")
        for x, y in points:
            if 0 <= y < height:
                draw.circle((left + x * scale, bottom - y * scale), 1.6,
                            fill="#67d5ff" if material == "water" else "#ffad66")
image.save(Path(__file__).with_name("maps.png"))
