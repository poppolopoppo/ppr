#!/usr/bin/env python3
"""Build static QA previews from the installed DDS (not source PNGs)."""

from __future__ import annotations

import json
import sys
from pathlib import Path

from PIL import Image, ImageDraw, ImageFont

ROOT = Path(__file__).resolve().parents[2]
TOOLS = ROOT / "tools" / "texture-forge"
sys.path.insert(0, str(TOOLS))
import qa_preview  # noqa: E402

TEXTURES = ROOT / "assets" / "worldgen" / "default" / "textures"
OUT = ROOT / "kb" / "evidence"
IDS = sorted(json.loads((ROOT / "kb" / "community-map.json").read_text())["materials"])
LEGEND = [
    ("albedo", "albedo"),
    ("normal", "normal"),
    ("height", "height"),
    ("ao", "AO"),
    ("roughness", "rough"),
    ("metallic", "metal"),
    ("emissive", "emissive"),
    ("transmission", "transmit"),
]


def font(size: int) -> ImageFont.FreeTypeFont | ImageFont.ImageFont:
    for path in ("/usr/share/fonts/TTF/DejaVuSans.ttf", "/usr/share/fonts/dejavu/DejaVuSans.ttf"):
        if Path(path).is_file():
            return ImageFont.truetype(path, size)
    return ImageFont.load_default()


TITLE = font(18)
LABEL = font(12)
SMALL = font(10)


def decode(stem: str) -> dict[str, Image.Image]:
    albedo = qa_preview._decode_dds(TEXTURES / f"{stem}.dds", "colour").convert("RGB")
    normal = qa_preview._reconstructed_normal(qa_preview._decode_dds(TEXTURES / f"{stem}_normal.dds", "normal"))
    arh = qa_preview._decode_dds(TEXTURES / f"arh_{stem}.dds", "surface")
    mat = qa_preview._decode_dds(TEXTURES / f"mat_{stem}.dds", "material")
    return {
        "albedo": albedo,
        "normal": normal,
        "height": arh.getchannel("B").convert("RGB"),
        "ao": arh.getchannel("R").convert("RGB"),
        "roughness": arh.getchannel("G").convert("RGB"),
        "metallic": mat.getchannel("R").convert("RGB"),
        "emissive": arh.getchannel("A").convert("RGB"),
        "transmission": mat.getchannel("B").convert("RGB"),
    }


def thumb(image: Image.Image, size: int) -> Image.Image:
    return image.resize((size, size), Image.Resampling.LANCZOS)


def stats(images: dict[str, Image.Image]) -> str:
    import numpy as np
    albedo = np.asarray(images["albedo"], np.float32) / 255.0
    normal = np.asarray(images["normal"], np.float32) / 255.0 * 2.0 - 1.0
    normal /= np.maximum(np.linalg.norm(normal, axis=-1, keepdims=True), 1e-6)
    rough = np.asarray(images["roughness"].getchannel("R"), np.float32) / 255.0
    emit = np.asarray(images["emissive"].getchannel("R"), np.float32) / 255.0
    return (f"R {rough.mean():.2f}±{rough.std():.2f}  "
            f"N {np.mean(np.abs(np.linalg.norm(normal, axis=-1) - 1) < 0.05) * 100:.0f}%  "
            f"E {(emit > 0.02).mean() * 100:.0f}%")


def channel_matrix() -> None:
    cell = 88
    label_w = 210
    header = 48
    width = label_w + cell * len(LEGEND)
    height = header + len(IDS) * (cell + 8) + 8
    sheet = Image.new("RGB", (width, height), (22, 23, 26))
    draw = ImageDraw.Draw(sheet)
    draw.text((10, 10), "PPR new material QA — installed DDS channels", font=TITLE, fill=(245, 245, 245))
    for index, (_, title) in enumerate(LEGEND):
        x = label_w + index * cell
        draw.text((x + 4, 26), title, font=LABEL, fill=(220, 220, 220))
    for row, stem in enumerate(IDS):
        images = decode(stem)
        y = header + row * (cell + 8)
        draw.text((8, y + 4), stem, font=LABEL, fill=(240, 240, 240))
        draw.text((8, y + 22), stats(images), font=SMALL, fill=(170, 175, 180))
        for column, (key, _) in enumerate(LEGEND):
            x = label_w + column * cell
            sheet.paste(thumb(images[key], cell - 4), (x + 2, y + 2))
            draw.rectangle((x, y, x + cell - 1, y + cell - 1), outline=(55, 58, 64))
    OUT.mkdir(parents=True, exist_ok=True)
    sheet.save(OUT / "qa-preview-channels.png")
    print(f"wrote {OUT / 'qa-preview-channels.png'} {sheet.size}")


def card_grid() -> None:
    card_w, card_h = 250, 286
    thumb_size = 70
    cols = 5
    rows = (len(IDS) + cols - 1) // cols
    header = 52
    sheet = Image.new("RGB", (card_w * cols + 12, card_h * rows + header + 12), (22, 23, 26))
    draw = ImageDraw.Draw(sheet)
    draw.text((10, 10), f"PPR new material QA — {len(IDS)} textured materials", font=TITLE, fill=(245, 245, 245))
    draw.text((10, 32), "albedo · normal · height / AO · rough · metal / emissive · transmit · ARH",
              font=SMALL, fill=(170, 175, 180))
    slots = [
        ("albedo", 0, 0), ("normal", 1, 0), ("height", 2, 0),
        ("ao", 0, 1), ("roughness", 1, 1), ("metallic", 2, 1),
        ("emissive", 0, 2), ("transmission", 1, 2),
    ]
    for index, stem in enumerate(IDS):
        images = decode(stem)
        card_x = 6 + (index % cols) * card_w
        card_y = header + 6 + (index // cols) * card_h
        draw.rectangle((card_x, card_y, card_x + card_w - 8, card_y + card_h - 8),
                       outline=(58, 62, 70), fill=(28, 30, 34))
        draw.text((card_x + 6, card_y + 4), stem, font=LABEL, fill=(245, 245, 245))
        draw.text((card_x + 6, card_y + 21), stats(images), font=SMALL, fill=(170, 175, 180))
        for key, column, row in slots:
            x = card_x + 6 + column * (thumb_size + 5)
            y = card_y + 38 + row * (thumb_size + 5)
            sheet.paste(thumb(images[key], thumb_size), (x, y))
            draw.rectangle((x, y, x + thumb_size - 1, y + thumb_size - 1), outline=(55, 58, 64))
        # ARH false-colour: R=AO, G=rough, B=height
        arh = Image.merge("RGB", (images["ao"].getchannel("R"),
                                  images["roughness"].getchannel("R"),
                                  images["height"].getchannel("R")))
        x = card_x + 6 + 2 * (thumb_size + 5)
        y = card_y + 38 + 2 * (thumb_size + 5)
        sheet.paste(thumb(arh, thumb_size), (x, y))
        draw.rectangle((x, y, x + thumb_size - 1, y + thumb_size - 1), outline=(55, 58, 64))
    sheet.save(OUT / "qa-preview.png")
    print(f"wrote {OUT / 'qa-preview.png'} {sheet.size}")


def main() -> int:
    OUT.mkdir(parents=True, exist_ok=True)
    channel_matrix()
    card_grid()
    summary = {
        "materials": IDS,
        "count": len(IDS),
        "source": "installed DDS decoded in memory",
        "preview": "qa-preview.html",
        "channels": "qa-preview-channels.png",
        "overview": "qa-preview.png",
    }
    (OUT / "qa-preview.json").write_text(json.dumps(summary, indent=2) + "\n")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
