"""
pprlib.sheets
=============
Contact sheets that mirror the two attached design documents:

  * sheet 1  "PPR — TERRAIN / ENVIRONMENT TILESET SHEET"  1448x1086
  * sheet 2  "PPR — TERRAIN / TILESET SHEET" (sediment)    1024x768
"""
from __future__ import annotations

import os
from typing import Dict, List, Optional, Sequence, Tuple

import numpy as np
from PIL import Image, ImageDraw, ImageFont

from .core import PALETTES, MATERIAL_IDS, render_material, to_u8

HERE = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FONT = "/usr/share/fonts/TTF/DejaVuSans.ttf"
FONT_B = "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf"

BG = (240, 243, 247)
NAVY = (26, 40, 57)
NAVY2 = (40, 58, 80)
INK = (34, 42, 52)
MUTED = (104, 114, 126)
CARD = (255, 255, 255)
BORDER = (205, 211, 220)

MATERIAL_LABELS = {
    "sediment": ("SEDIMENT / PALE STONE", "Soft granular rock, warm pebble beds"),
    "clay": ("CLAY / ORANGE EARTH", "Warm earth, saturated terracotta"),
    "dark_rock": ("DARK ROCK", "Dense coal-like clusters"),
    "metal_ore": ("METAL ORE ROCK", "Rock with glowing metallic ore"),
    "crystal": ("CRYSTAL BIOME ROCK", "Crystal-rich emissive rubble"),
    "cavern": ("BACKGROUND CAVERN FILL", "Distant silhouettes / void"),
    "water": ("WATER VOLUME", "Glowing fluid, rivers & lakes"),
}
CHANNEL_LABELS = [
    ("albedo", "Albedo", "Main color texture, baked variation"),
    ("normal", "Normal Map", "Surface detail for lighting"),
    ("emissive", "Emissive", "Glow sources (crystals, ore)"),
    ("height", "Height / Thickness", "Thickness for light diffusion"),
    ("ao", "Ambient Occlusion", "Cavity darkening, contact shadows"),
    ("roughness", "Roughness / Specular", "Wet/dry response"),
    ("material_id", "Material ID Mask", "Decals, VFX and logic"),
    ("wetness", "Wetness / Fluid Mask", "Darkens + smooths near water"),
    ("fog", "Media Density / Fog", "Fog, dust and water volumes"),
    ("transmittance", "Transmittance", "Subsurface + light bleeding"),
]
TRANSITION_ORDER = [15, 0, 3, 12, 9, 6, 1, 4, 7, 14, "bridge", "blob"]
MODULE_LABELS = {
    "carved_wall": "Carved wall with pipes",
    "platform_edge": "Platform edge",
    "ladder_shaft": "Ladder shaft cutout",
    "pipe_junction": "Pipe junction segment",
    "reservoir_tank": "Reservoir / tank niche",
    "crystal_pocket": "Crystal cave pocket",
    "waterfall_basin": "Waterfall / water basin",
}
NOTES = [
    "Terrain is rendered as a 2D grid with marching-squares boundary extraction.",
    "Material appearance is driven by texture bombing, 3–4 micro-variants per material.",
    "Keep clear biome separation and readable silhouettes at gameplay scale.",
    "Separate lighting-support textures from color/albedo for flexible FX.",
    "Crystal and liquid volumes contribute emissive indirect lighting.",
    "Favour compact, reusable modules for level dressing.",
    "Keep value contrast high enough for gameplay readability.",
]


# --------------------------------------------------------------------------
# drawing helpers
# --------------------------------------------------------------------------
def font(size: int, bold: bool = False) -> ImageFont.FreeTypeFont:
    return ImageFont.truetype(FONT_B if bold else FONT, size)


def fit_img(arr_or_img, w: int, h: int) -> Image.Image:
    if isinstance(arr_or_img, Image.Image):
        im = arr_or_img.convert("RGB")
    else:
        a = np.asarray(arr_or_img)
        if a.dtype != np.uint8:
            a = to_u8(a)
        im = Image.fromarray(a).convert("RGB")
    sw, sh = im.size
    scale = max(w / sw, h / sh)
    nw, nh = max(1, int(sw * scale + 0.5)), max(1, int(sh * scale + 0.5))
    im = im.resize((nw, nh), Image.LANCZOS)
    x = (nw - w) // 2
    y = (nh - h) // 2
    return im.crop((x, y, x + w, y + h))


def paste_img(sheet: Image.Image, img, box, radius: int = 5,
              border: bool = True, frame_col=(255, 255, 255)):
    x, y, w, h = box
    im = fit_img(img, w, h)
    mask = Image.new("L", (w, h), 0)
    ImageDraw.Draw(mask).rounded_rectangle([0, 0, w - 1, h - 1], radius, fill=255)
    sheet.paste(im, (x, y), mask)
    if border:
        d = ImageDraw.Draw(sheet)
        d.rounded_rectangle([x, y, x + w - 1, y + h - 1], radius,
                            outline=BORDER if frame_col == (255, 255, 255)
                            else frame_col, width=1)


def paste_rgba(sheet: Image.Image, rgba: np.ndarray, box):
    x, y, w, h = box
    arr = np.clip(rgba, 0, 1)
    im = Image.fromarray((arr * 255).astype(np.uint8), "RGBA")
    im = im.resize((w, h), Image.LANCZOS)
    sheet.paste(im, (x, y), im)


def text_c(d: ImageDraw.ImageDraw, cx: int, y: int, s: str,
           f: ImageFont.FreeTypeFont, fill=INK):
    w = d.textlength(s, font=f)
    d.text((cx - w / 2, y), s, font=f, fill=fill)


def wrap(d: ImageDraw.ImageDraw, s: str, f, max_w: int) -> List[str]:
    words = s.split()
    lines, cur = [], ""
    for word in words:
        t = (cur + " " + word).strip()
        if d.textlength(t, font=f) <= max_w:
            cur = t
        else:
            if cur:
                lines.append(cur)
            cur = word
    if cur:
        lines.append(cur)
    return lines


def section(sheet: Image.Image, x0: int, y0: int, x1: int, num: str,
            title: str, subtitle: str = "", h: int = 26):
    d = ImageDraw.Draw(sheet)
    d.rounded_rectangle([x0, y0, x1, y0 + h], 4, fill=NAVY)
    d.rounded_rectangle([x0 + 5, y0 + 4, x0 + 25, y0 + h - 4], 3, fill=NAVY2)
    d.text((x0 + 9, y0 + 5), num, font=font(13, True), fill=(255, 255, 255))
    d.text((x0 + 33, y0 + 5), title, font=font(13, True), fill=(255, 255, 255))
    if subtitle:
        sx = x0 + 45 + d.textlength(title, font=font(13, True))
        if sx + d.textlength(subtitle, font=font(9)) > x1 - 8:
            return
        d.text((sx, y0 + 8), subtitle, font=font(9), fill=(210, 219, 228))


def card(sheet: Image.Image, box, radius: int = 5):
    d = ImageDraw.Draw(sheet)
    d.rounded_rectangle(box, radius, fill=CARD, outline=BORDER)


# --------------------------------------------------------------------------
# pieces
# --------------------------------------------------------------------------
def header(sheet: Image.Image, title: str, subtitle: str, strip: np.ndarray,
           h: int = 88, big: int = 34, sub: int = 15):
    d = ImageDraw.Draw(sheet)
    d.rectangle([0, 0, sheet.width, h], fill=(255, 255, 255))
    d.line([0, h, sheet.width, h], fill=(213, 219, 227), width=1)
    d.text((24, 12), title, font=font(big, True), fill=(18, 26, 36))
    d.text((26, h - (18 if h < 70 else 30)), subtitle, font=font(sub),
           fill=(84, 96, 110))
    if strip is not None:
        sh = h - 16
        sw = 430
        x = sheet.width - sw - 20
        im = fit_img(strip, sw, sh)
        mask = Image.new("L", (sw, sh), 0)
        ImageDraw.Draw(mask).rounded_rectangle([0, 0, sw - 1, sh - 1], 5, fill=255)
        sheet.paste(im, (x, 8), mask)
        ov = Image.new("RGBA", (sw, sh), (8, 14, 22, 90))
        sheet.paste(Image.new("RGB", (sw, sh), (8, 14, 22)), (x, 8),
                    Image.composite(mask, Image.new("L", (sw, sh), 0),
                                    Image.new("L", (sw, sh), 90)))


def palette_panel(sheet: Image.Image, x: int, y: int, w: int, h: int,
                  rows: Sequence[Sequence[str]], title: str,
                  row_h: int = 32, gap: int = 7, font_size: int = 7):
    """Large in-game palette chips, grouped by family (warm / water / crystal)."""
    card(sheet, [x, y, x + w, y + h])
    d = ImageDraw.Draw(sheet)
    d.text((x + 8, y + 5), title, font=font(font_size + 1, True), fill=INK)
    top = y + 22
    avail = h - 30
    nr = len(rows)
    rh = min(row_h, (avail - gap * (nr - 1)) / nr)
    for i, cols in enumerate(rows):
        yy = int(top + i * (rh + gap))
        n = len(cols)
        cw = (w - 16 - (n - 1) * 4) / n
        for j, c in enumerate(cols):
            col = tuple(int(c[k:k + 2], 16) for k in (1, 3, 5))
            d.rounded_rectangle([x + 8 + j * (cw + 4), yy,
                                 x + 8 + j * (cw + 4) + cw, yy + rh],
                                2, fill=col)


def tile_card(sheet: Image.Image, tile: Dict, x: int, y: int, w: int,
              h: int, label: str, label_top: bool = False):
    card(sheet, [x, y, x + w, y + h])
    d = ImageDraw.Draw(sheet)
    lines = wrap(d, label, font(6, True), w - 6)[:2]
    if label_top:
        size = min(w - 8, h - 10 - 7 * len(lines))
        ix = x + (w - size) // 2
        iy = y + 6 + 7 * len(lines)
        ly = y + 3
    else:
        size = min(w - 8, h - 30)
        ix = x + (w - size) // 2
        iy = y + 4
        ly = y + h - 7 - 7 * len(lines)
    bgp = Image.new("RGB", (size, size), (22, 29, 40))
    sheet.paste(bgp, (ix, iy))
    paste_rgba(sheet, tile["rgba"], (ix, iy, size, size))
    for i, line in enumerate(lines):
        text_c(d, x + w // 2, ly + i * 7, line, font(6, True), INK)


def channel_card(sheet: Image.Image, arr: np.ndarray, x: int, y: int, w: int,
                 h: int, name: str, desc: str, dark: bool = False,
                 img_h: Optional[int] = None):
    card(sheet, [x, y, x + w, y + h])
    ih = img_h if img_h else h - 32
    paste_img(sheet, arr, (x + 5, y + 4, w - 10, ih), 3,
              frame_col=(230, 233, 238))
    if dark:
        d = ImageDraw.Draw(sheet)
        d.rectangle([x + 5, y + 4, x + w - 6, y + 4 + ih], fill=None)
    d = ImageDraw.Draw(sheet)
    d.text((x + 5, y + ih + 7), name, font=font(8, True), fill=INK)
    for i, line in enumerate(wrap(d, desc, font(6), w - 8)[:2]):
        d.text((x + 5, y + ih + 17 + i * 7), line, font=font(6), fill=MUTED)


def module_card(sheet: Image.Image, arr: np.ndarray, x: int, y: int, w: int,
                h: int, label: str):
    card(sheet, [x, y, x + w, y + h])
    paste_img(sheet, arr, (x + 4, y + 4, w - 8, h - 22), 4)
    d = ImageDraw.Draw(sheet)
    text_c(d, x + w // 2, y + h - 16, label, font(8, True), INK)


def mat_card(sheet: Image.Image, key: str, albedo: np.ndarray, detail: np.ndarray,
             x: int, y: int, w: int, h: int):
    card(sheet, [x, y, x + w, y + h])
    name, desc = MATERIAL_LABELS[key]
    d = ImageDraw.Draw(sheet)
    d.text((x + 5, y + 4), name, font=font(8, True), fill=INK)
    for i, line in enumerate(wrap(d, desc, font(6), w - 10)[:2]):
        d.text((x + 5, y + 15 + i * 7), line, font=font(6), fill=MUTED)
    paste_img(sheet, albedo, (x + 4, y + 29, w - 8, 68), 3)
    paste_img(sheet, detail, (x + 4, y + 101, w - 8, h - 106), 3)


# --------------------------------------------------------------------------
# Sheet 1
# --------------------------------------------------------------------------
def build_sheet1(b: Dict, out_path: str) -> str:
    W, H = 1448, 1086
    sheet = Image.new("RGB", (W, H), BG)
    header(sheet, "PPR — TERRAIN / ENVIRONMENT TILESET SHEET",
           "2D marching-squares terrain, texture bombing and lighting support "
           "for radiance cascades", b.get("banner1", b["banner"]), 88)

    # ---- 1 materials -----------------------------------------------------
    section(sheet, 24, 92, 1424, "1", "CORE TERRAIN MATERIALS",
            "Main terrain materials at game scale (left) and detailed "
            "close-ups (right). Same palette language as in-game.")
    cw, gap, ch = 168, 6, 168
    x = 24
    for key in MATERIAL_LABELS:
        swatch = b["materials"][key].get("card",
                                         b["materials"][key]["albedo"])
        detail = b["materials"][key]["detail"]
        mat_card(sheet, key, swatch, detail, x, 124, cw, ch)
        x += cw + gap
    palette_panel(sheet, 1238, 124, 186, ch, b["palette_chips"],
                  "PALETTE (from in-game)", row_h=32, gap=8, font_size=7)

    # ---- 2 transitions + 3 bombing --------------------------------------
    section(sheet, 24, 300, 782, "2", "MARCHING-SQUARES TRANSITION SET",
            "Key cases & organic silhouettes using texture bombing.")
    section(sheet, 800, 300, 1424, "3", "TEXTURE BOMBING / VARIATION STRATEGY",
            "Randomised layers keep materials cohesive.")

    cells = b["transition_cells"]
    tw, th, gapx, gapy = 124, 96, 3, 2
    for i, k in enumerate(TRANSITION_ORDER):
        key = f"case_{k:02d}" if isinstance(k, int) else k
        r, c = divmod(i, 6)
        tile = b["atlas"]["tiles"][key]
        label = b["transition_names"][key]
        tx = 24 + c * (tw + gapx)
        ty = 330 + r * (th + gapy)
        tile_card(sheet, tile, tx, ty, tw, th, label, label_top=True)

    # bombing strategy cards
    bx, by = 806, 332
    bw, bh = 116, 92
    card_labels = ["Base tile", "3–4 micro-variants", "Random rotation / mirror",
                   "Macro tint + hue shift", "Secondary detail clusters"]
    imgs = [b["bombing"]["variants"][0], b["variant_montage"],
            b["rot_montage"], b["tint_montage"], b["cluster_montage"]]
    for i, (lab, img) in enumerate(zip(card_labels, imgs)):
        x = bx + i * (bw + 6)
        card(sheet, [x, by, x + bw, by + bh])
        d = ImageDraw.Draw(sheet)
        text_c(d, x + bw // 2, by + 5, lab, font(6, True), INK)
        paste_img(sheet, img, (x + 4, by + 16, bw - 8, bh - 22), 3)

    # naive vs target comparison
    cy = 436
    comp_w, comp_h = 292, 86
    for i, (lab, img, tick) in enumerate([
            ("Avoid visible tiling / repeating patterns",
             b["bombing"]["naive"], "X"),
            ("Natural, non-repetitive texture bombing",
             b["bombing"]["target"], "OK")]):
        x = 813 + i * (comp_w + 12)
        card(sheet, [x, cy, x + comp_w, cy + 104])
        paste_img(sheet, img, (x + 6, cy + 6, comp_w - 12, comp_h - 2), 3)
        d = ImageDraw.Draw(sheet)
        col = (196, 58, 48) if tick == "X" else (44, 138, 74)
        d.ellipse([x + 6, cy + 92, x + 17, cy + 103], fill=col)
        d.text((x + 9.6, cy + 92.5), "✕" if tick == "X" else "✓",
               font=font(8, True), fill=(255, 255, 255))
        d.text((x + 22, cy + 92), lab, font=font(7), fill=INK)

    # ---- 4 channels ------------------------------------------------------
    section(sheet, 24, 538, 1424, "4", "LIGHTING SUPPORT CHANNELS",
            "Separate channels support radiance cascades, glow, AO and media "
            "effects.")
    cwid = (1400 - 9 * 6) // 10
    x = 24
    for i, (key, name, desc) in enumerate(CHANNEL_LABELS):
        arr = b["channels"][key]
        channel_card(sheet, arr, x, 568, cwid, 136, name, desc,
                     dark=(key in ("normal", "material_id")))
        x += cwid + 6

    # ---- 5 modules -------------------------------------------------------
    section(sheet, 24, 712, 1424, "5", "ENVIRONMENT MODULES",
            "Reusable environment pieces and layout examples built from the "
            "terrain materials.")
    mwid = (1400 - 6 * 8) // 7
    x = 24
    for key, arr in b["modules"].items():
        module_card(sheet, arr, x, 742, mwid, 164, MODULE_LABELS[key])
        x += mwid + 8

    # ---- 6 notes ---------------------------------------------------------
    section(sheet, 24, 916, 1424, "6", "TECHNICAL DESIGN NOTES",
            "Production rules used by this generator.")
    d = ImageDraw.Draw(sheet)
    card(sheet, [24, 948, 986, 1072])
    col_w = 470
    for i, note in enumerate(NOTES):
        cx = 36 + (i % 2) * col_w
        cy = 956 + (i // 2) * 17
        d.ellipse([cx, cy + 3, cx + 5, cy + 8], fill=NAVY2)
        for j, line in enumerate(wrap(d, note, font(7), col_w - 30)[:1]):
            d.text((cx + 11, cy), line, font=font(7), fill=INK)

    card(sheet, [996, 948, 1424, 1072])
    d.text((1008, 955), "GENERATED ASSET MANIFEST", font=font(8, True), fill=INK)
    stats = [
        ("Materials", f"{len(b['materials'])} / 7"),
        ("PBR + support channels", "10 per material"),
        ("Marching-squares cases", "16 + bridge + blob"),
        ("Micro-variants / material", "4"),
        ("Environment modules", f"{len(b['modules'])} / 7"),
        ("Validation gates", b.get("gate_line", "see validation_report.json")),
    ]
    for i, (k, v) in enumerate(stats):
        yy = 972 + i * 15
        d.text((1008, yy), k, font=font(7), fill=MUTED)
        d.text((1200, yy), str(v), font=font(7, True), fill=INK)
    d.text((1008, 1060), "ppr_generate.py --iterate  ·  validate_ppr_assets.py",
           font=font(6), fill=MUTED)

    sheet.save(out_path)
    return out_path


# --------------------------------------------------------------------------
# Sheet 2 (sediment deep dive)
# --------------------------------------------------------------------------
def build_sheet2(b: Dict, out_path: str) -> str:
    W, H = 1024, 768
    sheet = Image.new("RGB", (W, H), BG)
    header(sheet, "PPR — TERRAIN / TILESET SHEET",
           "2D marching-squares terrain, procedural pebble blending, and "
           "lighting support", b.get("banner2", b["banner"]), 60, 25, 10)

    # ---- 1 sediment main + closeups -------------------------------------
    section(sheet, 20, 66, 1004, "1", "CORE SEDIMENT / PALE STONE MATERIAL",
            "Main material (left) · detailed close-ups (right).")
    card(sheet, [20, 94, 574, 230])
    paste_img(sheet, b["sediment_strip"], (25, 99, 544, 118), 4)
    d = ImageDraw.Draw(sheet)
    d.text((30, 219), "Main material", font=font(7, True), fill=INK)
    d.text((470, 219), "Torn sediment pile · seamless source", font=font(6),
           fill=MUTED)
    for i, crop in enumerate(b["sediment_closeups"]):
        x = 582 + i * 98
        card(sheet, [x, 94, x + 94, 230])
        paste_img(sheet, crop, (x + 4, 99, 86, 118), 3)
        d.text((x + 6, 219), f"Detail {i + 1}", font=font(6), fill=INK)
    palette_panel(sheet, 882, 94, 122, 136, b["palette_chips"],
                  "PALETTE (from in-game)", row_h=24, gap=5, font_size=5)

    # ---- 2 transitions + 3 bombing --------------------------------------
    section(sheet, 20, 238, 352, "2", "MARCHING-SQUARES", "", 24)
    section(sheet, 360, 238, 1004, "3", "TEXTURE BOMBING / VARIATION STRATEGY",
            "Variants · rotations · macro tint · clusters", 24)
    tw, th = 54, 64
    for i, k in enumerate(TRANSITION_ORDER):
        key = f"case_{k:02d}" if isinstance(k, int) else k
        r, c = divmod(i, 6)
        tx = 20 + c * (tw + 2)
        ty = 266 + r * (th + 1)
        tile_card(sheet, b["atlas"]["tiles"][key], tx, ty, tw, th,
                  b["transition_names_short"][key])

    vimgs = [b["bombing"]["variants"][0], b["variant_montage"],
             b["rot_montage"], b["tint_montage"]]
    vlab = ["Base tile", "4 variants", "Rotate / mirror", "Macro tint"]
    for i, (img, lab) in enumerate(zip(vimgs, vlab)):
        x = 366 + i * 98
        card(sheet, [x, 266, x + 92, 356])
        paste_img(sheet, img, (x + 4, 270, 84, 68), 3)
        d.text((x + 5, 342), lab, font=font(6, True), fill=INK)
    for j, (img, ok, line1, line2) in enumerate([
            (b["bombing"]["target"], True, "✓  no visible tiling",
             "Natural texture bombing"),
            (b["bombing"]["naive"], False, "✕  repeating pattern",
             "Avoid visible tiling")]):
        x = 766 + j * 118
        card(sheet, [x, 266, x + 112, 396])
        paste_img(sheet, img, (x + 4, 270, 104, 76), 3)
        d = ImageDraw.Draw(sheet)
        col = (44, 138, 74) if ok else (196, 58, 48)
        d.ellipse([x + 6, 352, x + 17, 363], fill=col)
        d.text((x + 9.4, 352.5), "✓" if ok else "✕", font=font(7, True),
               fill=(255, 255, 255))
        d.text((x + 4, 368), line1, font=font(6, True), fill=col)
        d.text((x + 4, 378), line2, font=font(5), fill=MUTED)
    # keep detail cards inside the band
    for i in range(4):
        pass

    # ---- 4 channels ------------------------------------------------------
    section(sheet, 20, 402, 1004, "4", "LIGHTING SUPPORT CHANNELS",
            "Separate channels support radiance cascades, glow, AO and media "
            "effects.")
    cw2 = (984 - 9 * 5) // 10
    x = 20
    for key, name, desc in CHANNEL_LABELS:
        arr = b["channels"][key]
        card(sheet, [x, 430, x + cw2, 560])
        paste_img(sheet, arr, (x + 4, 434, cw2 - 8, 78), 3)
        d = ImageDraw.Draw(sheet)
        d.text((x + 4, 517), name, font=font(6, True), fill=INK)
        for i, line in enumerate(wrap(d, desc, font(5), cw2 - 8)[:2]):
            d.text((x + 4, 528 + i * 6), line, font=font(5), fill=MUTED)
        x += cw2 + 5

    # ---- 5 modules + 6 notes --------------------------------------------
    section(sheet, 20, 566, 742, "5", "ENVIRONMENT MODULES", "", 24)
    section(sheet, 750, 566, 1004, "6", "TECHNICAL NOTES", "", 24)
    mw = 99
    x = 20
    for key, arr in b["modules"].items():
        card(sheet, [x, 594, x + mw, 714])
        paste_img(sheet, arr, (x + 3, 598, mw - 6, 92), 3)
        d = ImageDraw.Draw(sheet)
        lab = MODULE_LABELS[key]
        for k, line in enumerate(wrap(d, lab, font(5, True), mw - 4)[:2]):
            text_c(d, x + mw // 2, 696 + k * 7, line, font(5, True), INK)
        x += mw + 3

    card(sheet, [750, 594, 1004, 752])
    d = ImageDraw.Draw(sheet)
    yy = 601
    for note in NOTES:
        for line in wrap(d, "• " + note, font(6), 244)[:2]:
            d.text((757, yy), line, font=font(6), fill=INK)
            yy += 8
        yy += 1

    d = ImageDraw.Draw(sheet)
    d.text((20, 750), "ppr_generate.py  ·  generated assets + validation: "
           "validation_report.json", font=font(6), fill=MUTED)

    sheet.save(out_path)
    return out_path
