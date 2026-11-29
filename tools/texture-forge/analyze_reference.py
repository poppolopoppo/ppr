"""
analyze_reference.py
====================
Extracts the measurable part of the art direction from the three reference
sheets (PPR_env.png / PPR_env2.jpg / PPR_env3.jpg) and writes
`reference_spec.json`.

For every material swatch we measure:
  * k-means palette (what colours the sheet actually uses)
  * luminance percentiles + contrast
  * saturation / hue
  * edge density (stylised silhouette readability)
  * radial power-spectrum slope (detail frequency mix)
  * highlight / shadow coverage

Those numbers become the validation targets used by validate_ppr_assets.py.
Run:  python3 analyze_reference.py
"""
from __future__ import annotations

import json
import os
from typing import Dict, Tuple

import cv2
import numpy as np

HERE = os.path.dirname(os.path.abspath(__file__))
CROP_DIR = os.path.join(HERE, "ref_crops")


# --------------------------------------------------------------------------
# Crop boxes measured on the reference sheets (x0, y0, x1, y1)
# --------------------------------------------------------------------------
SHEET1_CROPS: Dict[str, Tuple[int, int, int, int]] = {
    # Section 1 -- core terrain materials (one pile per material)
    "sediment":      (40, 156, 186, 292),
    "clay":          (216, 156, 362, 292),
    "dark_rock":     (392, 156, 538, 292),
    "metal_ore":     (568, 156, 714, 292),
    "crystal":       (744, 156, 890, 292),
    "cavern_fill":   (920, 156, 1066, 292),
    "water":         (1096, 156, 1242, 292),
    # Section 4 -- lighting support channels (sediment pile)
    "ch_albedo":     (40, 690, 186, 820),
    "ch_normal":     (217, 690, 363, 820),
    "ch_emissive":   (393, 690, 539, 820),
    "ch_height":     (570, 690, 716, 820),
    "ch_ao":         (746, 690, 892, 820),
    "ch_roughness":  (922, 690, 1068, 820),
    # Section 2 -- marching squares examples
    "ms_top_edge":   (232, 404, 348, 492),
    "ms_blob":       (772, 520, 886, 592),
}

SHEET2_CROPS: Dict[str, Tuple[int, int, int, int]] = {
    # Section 1 -- large sediment strip + detail close-ups
    "sediment_strip":   (30, 112, 606, 276),
    "sediment_detail1": (622, 118, 756, 254),
    "sediment_detail2": (768, 118, 902, 254),
    "sediment_detail3": (914, 118, 1008, 254),
    # Section 2 -- autotiles
    "s2_top_edge":      (192, 300, 296, 390),
    "s2_blob":          (522, 410, 622, 494),
    # Section 4 -- masks
    "s2_normal":        (104, 486, 214, 584),
    "s2_ao":            (332, 486, 444, 584),
}


SHEET3_CROPS: Dict[str, Tuple[int, int, int, int]] = {
    # Section 1 -- advanced-biome materials, two rows: intrinsic pile (row 1)
    # and near-intrinsic zoom close-up (row 2)
    "muck":              (21, 102, 129, 167),
    "muck_zoom":         (21, 169, 129, 229),
    "refined_carbon":    (264, 102, 374, 167),
    "refined_carbon_zoom": (264, 169, 374, 229),
    "rusted_ore":        (507, 102, 616, 167),
    "rusted_ore_zoom":   (507, 169, 616, 229),
    "halite":            (628, 102, 739, 167),
    "halite_zoom":       (628, 169, 739, 229),
    "water":             (753, 102, 865, 167),
    "water_zoom":        (753, 169, 865, 229),
    # Section 2 -- marching squares examples
    "ms_top_edge":       (178, 285, 249, 347),
    "ms_blob":           (441, 377, 509, 435),
    # Section 4 -- lighting support channels (muck pile / fog media)
    "ch_albedo":         (19, 495, 95, 564),
    "ch_normal":         (104, 495, 179, 564),
    "ch_emissive":       (183, 495, 261, 564),
    "ch_height":         (270, 495, 349, 564),
    "ch_ao":             (357, 495, 436, 564),
    "ch_roughness":      (447, 495, 525, 564),
    "ch_wetness":        (664, 495, 746, 564),
    "ch_mediafog":       (757, 495, 897, 564),
    "ch_transmittance":  (907, 495, 998, 564),
}


def _load(path: str) -> np.ndarray:
    im = cv2.imread(path, cv2.IMREAD_COLOR)
    if im is None:
        raise FileNotFoundError(path)
    return cv2.cvtColor(im, cv2.COLOR_BGR2RGB)


def background_mask(rgb: np.ndarray) -> np.ndarray:
    """True where the pixel belongs to a texture (not sheet border / black bg)."""
    f = rgb.astype(np.float32) / 255.0
    mx = f.max(axis=2)
    mn = f.min(axis=2)
    dark_bg = mx < 0.16
    white_border = mn > 0.93
    return ~(dark_bg | white_border)


def kmeans_palette(rgb: np.ndarray, k: int = 6) -> np.ndarray:
    pix = rgb.reshape(-1, 3).astype(np.float32)
    # deterministic sub-sample
    rs = np.random.RandomState(7)
    if len(pix) > 20000:
        pix = pix[rs.choice(len(pix), 20000, replace=False)]
    criteria = (cv2.TERM_CRITERIA_EPS + cv2.TERM_CRITERIA_MAX_ITER, 40, 0.5)
    _, labels, centers = cv2.kmeans(
        pix, k, None, criteria, 6, cv2.KMEANS_PP_CENTERS
    )
    centers = np.clip(centers, 0, 255).astype(np.uint8)
    counts = np.bincount(labels.ravel(), minlength=k).astype(np.float64)
    order = np.argsort(-counts)
    return centers[order]


def spectrum_slope(gray: np.ndarray) -> float:
    """Slope of log radial power vs log frequency (lower = chunkier)."""
    g = gray.astype(np.float32) / 255.0
    g = g - g.mean()
    h, w = g.shape
    win = np.outer(np.hanning(h), np.hanning(w)).astype(np.float32)
    f = np.fft.fftshift(np.abs(np.fft.fft2(g * win)) ** 2)
    cy, cx = h // 2, w // 2
    yy, xx = np.ogrid[:h, :w]
    r = np.sqrt((yy - cy) ** 2 + (xx - cx) ** 2).astype(np.int32)
    nb = min(h, w) // 2
    radial = np.bincount(r.ravel(), f.ravel(), minlength=nb + 1)[: nb + 1]
    counts = np.bincount(r.ravel(), minlength=nb + 1)[: nb + 1]
    radial = radial / np.maximum(counts, 1)
    lo, hi = 4, nb // 2
    fr = np.arange(lo, hi)
    vals = np.log(np.maximum(radial[lo:hi], 1e-12))
    slope = np.polyfit(np.log(fr), vals, 1)[0]
    return float(slope)


def measure(rgb: np.ndarray, k: int = 6) -> dict:
    mask = background_mask(rgb)
    if mask.sum() < 0.35 * mask.size:  # crop mostly background -> relax
        mask = np.ones_like(mask)
    gray = cv2.cvtColor(rgb, cv2.COLOR_RGB2GRAY)
    vals = gray[mask]
    p = np.percentile(vals, [5, 10, 25, 50, 75, 90, 95]).tolist()

    hsv = cv2.cvtColor(rgb, cv2.COLOR_RGB2HSV)
    sat = hsv[..., 1][mask].mean() / 255.0
    # circular mean hue
    hh = hsv[..., 0][mask].astype(np.float32) * (np.pi / 90.0)
    hue = float(np.degrees(np.arctan2(np.sin(hh).mean(), np.cos(hh).mean())) % 360)

    gx = cv2.Sobel(gray, cv2.CV_32F, 1, 0, ksize=3)
    gy = cv2.Sobel(gray, cv2.CV_32F, 0, 1, ksize=3)
    mag = np.sqrt(gx * gx + gy * gy)
    edge_density = float((mag > 38).mean())

    lum = vals.astype(np.float32)
    hi_cov = float((lum > np.percentile(lum, 92)).mean())
    sh_cov = float((lum < np.percentile(lum, 22)).mean())

    pal = kmeans_palette(rgb, k)

    return {
        "palette": [int(v) for c in pal for v in c],
        "luminance_p": [round(v, 2) for v in p],
        "contrast": round(float(p[6] - p[0]), 2),
        "saturation": round(float(sat), 4),
        "hue_deg": round(hue, 2),
        "edge_density": round(edge_density, 5),
        "spectrum_slope": round(spectrum_slope(gray), 4),
        "highlight_coverage": round(hi_cov, 4),
        "shadow_coverage": round(sh_cov, 4),
        "mean_rgb": [round(float(v), 2) for v in rgb[mask].mean(axis=0)],
    }


def main() -> None:
    os.makedirs(CROP_DIR, exist_ok=True)
    sheets = {
        "PPR_env.png": _load(os.path.join(HERE, "PPR_env.png")),
        "PPR_env2.jpg": _load(os.path.join(HERE, "PPR_env2.jpg")),
        "PPR_env3.jpg": _load(os.path.join(HERE, "PPR_env3.jpg")),
    }

    spec = {
        "source_sheets": {
            "PPR_env.png": list(sheets["PPR_env.png"].shape[1::-1]),
            "PPR_env2.jpg": list(sheets["PPR_env2.jpg"].shape[1::-1]),
            "PPR_env3.jpg": list(sheets["PPR_env3.jpg"].shape[1::-1]),
        },
        "materials": {},
        "channels": {},
        "transitions": {},
    }

    for name, box in SHEET1_CROPS.items():
        rgb = sheets["PPR_env.png"]
        box = (box[0] + 13, box[1] + 13, box[2] - 13, box[3] - 13)
        crop = rgb[box[1]:box[3], box[0]:box[2]]
        cv2.imwrite(
            os.path.join(CROP_DIR, f"s1_{name}.png"),
            cv2.cvtColor(crop, cv2.COLOR_RGB2BGR),
        )
        m = measure(crop)
        m["crop"] = list(box)
        if name.startswith("ch_"):
            spec["channels"][name[3:]] = m
        elif name.startswith("ms_"):
            spec["transitions"][name[3:]] = m
        else:
            spec["materials"][name] = m

    for name, box in SHEET2_CROPS.items():
        rgb = sheets["PPR_env2.jpg"]
        box = (box[0] + 8, box[1] + 8, box[2] - 8, box[3] - 8)
        crop = rgb[box[1]:box[3], box[0]:box[2]]
        cv2.imwrite(
            os.path.join(CROP_DIR, f"s2_{name}.png"),
            cv2.cvtColor(crop, cv2.COLOR_RGB2BGR),
        )
        m = measure(crop)
        m["crop"] = list(box)
        if name.startswith("s2_"):
            spec["transitions"][name[3:]] = m
        else:
            spec["materials"][name] = m

    for name, box in SHEET3_CROPS.items():
        rgb = sheets["PPR_env3.jpg"]
        box = (box[0] + 8, box[1] + 8, box[2] - 8, box[3] - 8)
        crop = rgb[box[1]:box[3], box[0]:box[2]]
        cv2.imwrite(
            os.path.join(CROP_DIR, f"s3_{name}.png"),
            cv2.cvtColor(crop, cv2.COLOR_RGB2BGR),
        )
        m = measure(crop)
        m["crop"] = list(box)
        if name.startswith("ch_"):
            section, key = spec["channels"], name[3:]
        elif name.startswith("ms_"):
            section, key = spec["transitions"], name[3:]
        else:
            section, key = spec["materials"], name
        # keep sheet-1/2 entries intact: suffix colliding sheet-3 keys
        if key in section:
            key = key + "_3"
        section[key] = m

    # design-sheet palette panels, read as explicit palette evidence
    spec["palette_panels"] = {
        "sheet1": [int(v) for row in kmeans_palette(
            sheets["PPR_env.png"][112:312, 1250:1432], 10) for v in row],
        "sheet2": [int(v) for row in kmeans_palette(
            sheets["PPR_env2.jpg"][90:238, 884:1002], 8) for v in row],
        "sheet3": [int(v) for row in kmeans_palette(
            sheets["PPR_env3.jpg"][101:211, 880:1001], 10) for v in row],
    }

    with open(os.path.join(HERE, "reference_spec.json"), "w") as fh:
        json.dump(spec, fh, indent=2)

    # quick readability dump
    print(f"{'material':16s} {'contrast':>8s} {'edge':>7s} {'slope':>7s} "
          f"{'sat':>5s} {'hue':>6s}")
    for name, m in spec["materials"].items():
        print(f"{name:16s} {m['contrast']:8.1f} {m['edge_density']:7.4f} "
              f"{m['spectrum_slope']:7.2f} {m['saturation']:5.2f} "
              f"{m['hue_deg']:6.1f}")
    print("\nwrote reference_spec.json + ref_crops/")


if __name__ == "__main__":
    main()
