"""Equal-scale crops of the actual sample positions, not rendered splats."""
from pathlib import Path
import os
import sys

import numpy as np
from PIL import Image, ImageDraw, ImageFont

folders = list(map(Path, sys.argv[1:]))
canvas = Image.new("RGB", (580 * len(folders), 1150), "#101922")
draw = ImageDraw.Draw(canvas)
font = ImageFont.truetype("DejaVuSans.ttf", 17)
for i, folder in enumerate(folders):
    left = i * 580 + 10
    for tick, bottom, x0, y0, scale in [(180, 400, 18, 19, 20),
                                         (660, 780, 18, 2, 20),
                                         (3480, 1140, 22, 1, 28)]:
        rows = np.fromfile(folder / f"lab_magma_tick_{tick:04d}.pprbasin", "<f4", offset=52).reshape(-1, 24)
        p = rows[:, :2] - [275, 35]
        draw.text((left, bottom - 358), f"{folder.name}   t={tick}", font=font)
        for x, y, w in [(0, 0, 96), (17, 22, 6), (28, 34, 8), (41, 22, 6)]:
            if x + w <= x0 or y + 2 <= y0 or y >= y0 + 310 / scale:
                continue
            draw.rectangle((left + max(0, x - x0) * scale, bottom - min(310, (y + 2 - y0) * scale),
                            left + min(560, (x + w - x0) * scale), bottom - max(0, y - y0) * scale),
                           fill="#435163")
        for x, y in (p - [x0, y0]) * scale:
            if 0 <= x < 560 and 0 <= y < 310:
                draw.circle((left + x, bottom - y), scale * 0.1, fill="#ffb670")
canvas.save(Path(__file__).with_name(os.getenv("CP2_STRANDS", "strands.png")))
