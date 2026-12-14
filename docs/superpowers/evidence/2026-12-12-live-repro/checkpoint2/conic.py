"""Compare the same frozen particle rows rendered with three conic settings."""
import csv
import sys
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw, ImageFont

root = Path(sys.argv[1])
dest = Path(__file__).parent
writer = csv.writer(sys.stdout, lineterminator="\n")
writer.writerow(["rows", "snapshot", "mode", "changed_records", "threshold_flips", "max_abs_delta_D"])
for name in sys.argv[2:]:
    canvas = Image.new("RGB", (1920, 670), "#101922")
    draw = ImageDraw.Draw(canvas)
    modes = ["isotropic", "native", "settled"]
    for i, mode in enumerate(modes):
        draw.text((640*i+10, 5), f"{name} / {mode}", font=ImageFont.truetype("DejaVuSans.ttf", 20))
    for snapshot in sorted((root / (name + "-native")).glob("*.rgba")):
        native = np.fromfile(snapshot, "<f4").reshape((360, 640, 4))
        for i, mode in enumerate(modes):
            path = root / (name + "-" + mode) / snapshot.name
            data = np.fromfile(path, "<f4").reshape(native.shape)
            gt = 4*data[..., 0] > data[..., 1]
            flips = gt != (4*native[..., 0] > native[..., 1])
            writer.writerow([name, snapshot.stem, mode, (data != native).any(axis=2).sum(),
                             flips.sum(), np.max(abs(data[..., 0]-native[..., 0]))*4])
            if "magma" not in snapshot.name:
                continue
            image = Image.fromarray(np.uint8(np.clip(data[..., 0]*4, 0, 1)*255))
            y, top, bottom = {"0180": (36, 60, 310), "0660": (290, 165, 355),
                              "3480": (484, 270, 355)}[snapshot.stem[-4:]]
            crop = image.crop((0, top, 640, bottom))
            if y == 484:
                crop = crop.crop((120, 0, 440, 85)).resize((640, 170), Image.Resampling.NEAREST)
            canvas.paste(crop, (640*i, y))
    canvas.save(dest / (name + "-conic.png"))
