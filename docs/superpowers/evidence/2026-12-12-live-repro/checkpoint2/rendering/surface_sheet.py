"""P1 4x: actual HDR (fixed display curve), coverage diagnostics, candidate."""
import sys
from pathlib import Path
import numpy as np
from PIL import Image, ImageDraw


def panels(folder):
    p = Path(folder)
    meta = (p / 'stage0.txt').read_text().splitlines()
    w, h, _ = map(int, meta[1].split())
    hdr = np.fromfile(p / 'stage03', '<f2').reshape(720, 1920, 4)
    native = np.memmap(p / 'stage0.samples', mode='r', dtype='<f4').reshape(h, w, 4, 16)
    shift = int(native[50, 50, 0, 3])
    y = np.arange(330, 650)[:, None] + (shift >> 1)
    x = np.arange(1920)[None, :] + (shift & 1)
    sample = native[y//2+1, x//2+1, (y%2)*2+x%2]
    rgb = np.maximum(0., hdr[330:650, :, :3].astype(float))
    colors = (rgb/(1+rgb))**(1/2.2)
    channels = sample[..., [7, 4, 10]]
    return colors, channels


sheet = Image.new("RGB", (1920, 3*3*344))
draw = ImageDraw.Draw(sheet)
for i, pair in enumerate(sys.argv[1:]):
    tick, a, b = pair.split(':')
    original, stages = panels(a)
    trial, _ = panels(b)
    for j, (pixels, title) in enumerate([(original, "A: resolved HDR"),
                                         (stages, "A: red depth rejection, green clipped body, blue visible marker"),
                                         (trial, "B: resolved HDR")]):
        top = (3*i+j)*344
        draw.text((6, top+3), f"tick {tick} | P1 4x | {title}", fill="white")
        sheet.paste(Image.fromarray(np.uint8(255*np.clip(pixels, 0, 1))), (0, top+24))
sheet.save("surface.png")
