#!/usr/bin/env python3
"""Contact sheet of exported Material Maker community candidates."""

from __future__ import annotations

import json
import math
from pathlib import Path

import cv2
import numpy as np
from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parents[2]
CANDIDATES = Path("/tmp/opencode/mm_candidates")
OUT = ROOT / "kb" / "evidence" / "mm-candidates.png"


def load(path: Path, size: int) -> Image.Image:
    if not path.is_file():
        return Image.new("RGB", (size, size), (45, 45, 45))
    image = cv2.imread(str(path), cv2.IMREAD_UNCHANGED)
    if image is None:
        return Image.new("RGB", (size, size), (45, 45, 45))
    if image.ndim == 2:
        image = np.stack([image] * 3, axis=-1)
    if image.shape[2] == 4:
        image = image[..., :3]
    image = cv2.cvtColor(image, cv2.COLOR_BGR2RGB)
    if image.dtype != np.uint8:
        image = np.clip(image * 255.0, 0, 255).astype(np.uint8) if image.dtype.kind == "f" else image.astype(np.uint8)
    return Image.fromarray(image).resize((size, size), Image.Resampling.LANCZOS)


def font(size: int):
    for path in ("/usr/share/fonts/TTF/DejaVuSans.ttf", "/usr/share/fonts/dejavu/DejaVuSans.ttf"):
        if Path(path).is_file():
            return ImageFont.truetype(path, size)
    return ImageFont.load_default()


def main() -> int:
    mapping = json.loads((ROOT / "kb" / "community-map.json").read_text())
    meta = {str(item["id"]): item for item in json.loads((ROOT / "kb" / "manifest.json").read_text())["materials"]}
    ids = sorted({str(entry["source_id"]) for entry in mapping["materials"].values()}, key=int)
    cards = []
    for source_id in ids:
        directory = CANDIDATES / source_id
        cards.append((source_id, meta.get(source_id, {}).get("title", ""), directory))

    card_w, card_h = 250, 230
    cols = 6
    rows = math.ceil(len(cards) / cols)
    sheet = Image.new("RGB", (cols * card_w + 12, rows * card_h + 60), (22, 23, 26))
    draw = ImageDraw.Draw(sheet)
    title = font(18)
    label = font(11)
    draw.text((10, 10), "Material Maker CC0 candidates", font=title, fill=(245, 245, 245))
    draw.text((10, 34), "albedo / normal / height / rough / AO", font=label, fill=(170, 175, 180))
    for index, (source_id, title_text, directory) in enumerate(cards):
        x = 6 + (index % cols) * card_w
        y = 54 + (index // cols) * card_h
        draw.rectangle((x, y, x + card_w - 8, y + card_h - 8), outline=(58, 62, 70), fill=(28, 30, 34))
        draw.text((x + 6, y + 4), f"{source_id}  {title_text[:28]}", font=label, fill=(245, 245, 245))
        sheet.paste(load(directory / f"{source_id}_albedo.png", 112), (x + 6, y + 22))
        for slot, suffix in enumerate(("_normal.png", "_displace.exr", "_rough.exr", "_occlusion.exr")):
            thumb = load(directory / f"{source_id}{suffix}", 55)
            sheet.paste(thumb, (x + 124 + (slot % 2) * 58, y + 22 + (slot // 2) * 58))
    OUT.parent.mkdir(parents=True, exist_ok=True)
    sheet.save(OUT)
    print(f"wrote {OUT} {sheet.size}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
