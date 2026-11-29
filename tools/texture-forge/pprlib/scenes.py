"""
pprlib.scenes
=============
Reusable environment modules built from the terrain materials, following the
reference sheet's level-dressing set: carved wall with pipes, platform edge,
ladder shaft cutout, pipe junction, reservoir/tank niche, crystal cave pocket,
waterfall/water basin.
"""
from __future__ import annotations

from typing import Dict, Tuple

import cv2
import numpy as np

from .core import (PALETTE_RGB, _glow_blob, _stamp_crystal, fbm, rgb,
                   render_material, smoothstep)

MODULES = ["carved_wall", "platform_edge", "ladder_shaft", "pipe_junction",
           "reservoir_tank", "crystal_pocket", "waterfall_basin"]

COPPER = rgb("#A9602F")
COPPER_HI = rgb("#E39A55")
COPPER_DK = rgb("#5C2E14")
WOOD = rgb("#6B4526")
WOOD_HI = rgb("#A87845")
WOOD_DK = rgb("#33200F")
METAL = rgb("#4A4650")
METAL_HI = rgb("#9B94A2")
METAL_DK = rgb("#211F27")
WARM = np.array([1.0, 0.62, 0.24], np.float32)


# --------------------------------------------------------------------------
# small drawing helpers (all operate on float RGB canvases)
# --------------------------------------------------------------------------
def base(name: str, w: int, h: int, seed: int, gain: float = 1.0,
         tint=(1.0, 1.0, 1.0)) -> np.ndarray:
    s = max(w, h)
    m = render_material(name, s, seed)
    img = m["albedo"][:h, :w].copy() * gain
    return np.clip(img * np.array(tint, np.float32), 0, 1)


def rounded_mask(w: int, h: int, box, radius: int) -> np.ndarray:
    x0, y0, x1, y1 = box
    m = np.zeros((h, w), np.uint8)
    r = min(radius, (x1 - x0) // 2, (y1 - y0) // 2)
    cv2.rectangle(m, (x0 + r, y0), (x1 - r, y1), 255, -1)
    cv2.rectangle(m, (x0, y0 + r), (x1, y1 - r), 255, -1)
    for cx, cy in ((x0 + r, y0 + r), (x1 - r, y0 + r),
                   (x0 + r, y1 - r), (x1 - r, y1 - r)):
        cv2.circle(m, (cx, cy), r, 255, -1)
    return m.astype(np.float32) / 255.0


def ellipse_mask(w: int, h: int, cx: float, cy: float, rx: float,
                 ry: float, angle: float = 0) -> np.ndarray:
    m = np.zeros((h, w), np.uint8)
    cv2.ellipse(m, (int(cx), int(cy)), (int(rx), int(ry)), angle, 0, 360, 255, -1)
    return m.astype(np.float32) / 255.0


def blur(m: np.ndarray, r: float) -> np.ndarray:
    return cv2.GaussianBlur(m, (0, 0), r)


def over(c: np.ndarray, mask: np.ndarray, color, strength: float = 1.0):
    m = np.clip(mask * strength, 0, 1)[..., None]
    c *= 1 - m
    c += m * np.array(color, np.float32)
    return c


def blend_tex(c: np.ndarray, mask: np.ndarray, tex: np.ndarray,
              strength: float = 1.0, gain: float = 1.0):
    m = np.clip(mask * strength, 0, 1)[..., None]
    c *= 1 - m
    c += m * np.clip(tex * gain, 0, 1)
    return c


def add_glow(c: np.ndarray, cx: float, cy: float, radius: float, color,
             gain: float):
    h, w = c.shape[:2]
    yy, xx = np.mgrid[0:h, 0:w].astype(np.float32)
    g = np.exp(-(((xx - cx) ** 2 + (yy - cy) ** 2) / (2 * radius ** 2)))
    c += g[..., None] * np.array(color, np.float32) * gain
    return c


def shadow(c: np.ndarray, mask: np.ndarray, dx: int, dy: int, radius: float,
           strength: float = 0.55):
    sh = blur(np.roll(np.roll(mask, dy, 0), dx, 1), radius)
    c *= (1 - np.clip(sh * strength, 0, 1))[..., None]
    return c


def poly_mask(w: int, h: int, pts) -> np.ndarray:
    m = np.zeros((h, w), np.uint8)
    cv2.fillPoly(m, [np.round(np.array(pts)).astype(np.int32)], 255,
                 lineType=cv2.LINE_AA)
    return m.astype(np.float32) / 255.0


def pipe(c: np.ndarray, pts, width: int, base_col=COPPER,
         hi_col=COPPER_HI, dk_col=COPPER_DK, rivets: bool = True):
    h, w = c.shape[:2]
    m = np.zeros((h, w), np.uint8)
    p = np.array(pts, np.int32)
    cv2.polylines(m, [p], False, 255, width + 3, cv2.LINE_AA)
    shadow(c, m.astype(np.float32) / 255, 3, 5, 4, 0.7)
    over(c, m.astype(np.float32) / 255, dk_col)
    m2 = np.zeros((h, w), np.uint8)
    cv2.polylines(m2, [p], False, 255, width, cv2.LINE_AA)
    over(c, m2.astype(np.float32) / 255, base_col)
    m3 = np.zeros((h, w), np.uint8)
    cv2.polylines(m3, [p - np.array([2, 3])], False, 255, max(2, width // 3),
                  cv2.LINE_AA)
    over(c, m3.astype(np.float32) / 255, hi_col, 0.85)

    if rivets:
        acc = 0.0
        for i in range(len(p) - 1):
            a, b = p[i].astype(np.float32), p[i + 1].astype(np.float32)
            seg = float(np.linalg.norm(b - a))
            n = max(1, int(seg / (width * 0.9)))
            for k in range(n + 1):
                q = a + (b - a) * (k / n)
                acc += 1
                mm = np.zeros((h, w), np.uint8)
                cv2.circle(mm, (int(q[0]), int(q[1])), max(1, width // 8),
                           255, -1, cv2.LINE_AA)
                over(c, mm.astype(np.float32) / 255, hi_col, 0.5)
        # flanges at the endpoints
        for q in (p[0], p[-1]):
            mm = np.zeros((h, w), np.uint8)
            cv2.circle(mm, (int(q[0]), int(q[1])), width // 2 + 3, 255, -1,
                       cv2.LINE_AA)
            over(c, mm.astype(np.float32) / 255, dk_col, 0.75)
            cv2.circle(mm, (int(q[0]), int(q[1])), width // 2 + 1, 0, -1,
                       cv2.LINE_AA)
            over(c, mm.astype(np.float32) / 255, base_col, 0.4)
    return c


def plank(c: np.ndarray, box, horizontal: bool = True, seed: int = 0):
    x0, y0, x1, y1 = box
    m = np.ones(c.shape[:2], np.float32) * 0.0
    m[y0:y1, x0:x1] = 1.0
    rng = np.random.default_rng(seed)
    n = np.zeros(c.shape[:2], np.float32)
    yy, xx = np.mgrid[0:c.shape[0], 0:c.shape[1]]
    coord = yy if horizontal else xx
    n = (0.5 + 0.5 * np.sin(coord * 0.55 + 2.0 * (fbm(max(c.shape), rng, 8, 2)
                                                 [:c.shape[0], :c.shape[1]] - 0.5)))
    col = WOOD * (0.75 + 0.35 * n[..., None])
    over(c, m, WOOD_DK)
    blend_tex(c, m, np.clip(col, 0, 1), 1.0)
    edge = np.zeros_like(m)
    edge[y0:y0 + 2, x0:x1] = 1
    over(c, edge, WOOD_HI, 0.7)
    edge2 = np.zeros_like(m)
    edge2[y1 - 3:y1, x0:x1] = 1
    over(c, edge2, WOOD_DK, 0.8)
    return c


def stone_rim(c: np.ndarray, mask: np.ndarray, light=0.7):
    k = max(3, int(min(c.shape[:2]) * 0.02)) * 2 + 1
    outer = cv2.dilate(mask.astype(np.uint8), np.ones((k, k), np.uint8))
    ring = np.clip(outer.astype(np.float32) - mask, 0, 1)
    ov = np.roll(np.roll(mask, 2, 0), 2, 1)
    hi = np.clip(ring * ov, 0, 1)
    over(c, ring, (0.16, 0.10, 0.07), 0.75)
    over(c, hi, (0.92, 0.72, 0.48), light)
    return c


def vignette(c: np.ndarray, strength: float = 0.55):
    h, w = c.shape[:2]
    yy, xx = np.mgrid[0:h, 0:w].astype(np.float32)
    nx = (xx - w / 2) / (w / 2)
    ny = (yy - h / 2) / (h / 2)
    v = np.clip(1.0 - (nx * nx + ny * ny) * 0.35 * strength, 0, 1)
    return c * v[..., None]


def bloom(c: np.ndarray, threshold: float = 0.72, gain: float = 0.35):
    lum = c.mean(axis=2, keepdims=True)
    bright = np.clip((lum - threshold) / (1 - threshold + 1e-5), 0, 1) * lum
    b = cv2.GaussianBlur(bright, (0, 0), max(2.0, c.shape[1] * 0.02))
    if b.ndim == 2:
        b = b[..., None]
    return np.clip(c + b * gain, 0, 1)


def finish(c: np.ndarray) -> np.ndarray:
    c = bloom(c, 0.86, 0.16)
    c = vignette(c, 0.55)
    c = np.clip(c, 0, 1)
    # gentle S-curve for that painted look
    return np.clip(c * 1.04 - 0.02, 0, 1)


def rubble(c: np.ndarray, rng: np.random.Generator, n: int, y0: int, y1: int,
           palette: str = "sediment", size: float = 9.0):
    pal = PALETTE_RGB[palette]
    h, w = c.shape[:2]
    for _ in range(n):
        cx = rng.integers(0, w)
        cy = rng.integers(y0, max(y0 + 1, y1))
        r = rng.uniform(size * 0.4, size)
        m = ellipse_mask(w, h, cx, cy, r, r * rng.uniform(0.6, 1.0))
        col = pal[rng.integers(2, len(pal))]
        over(c, m, col * 0.8, 0.9)
        hi = ellipse_mask(w, h, cx - r * 0.25, cy - r * 0.3, r * 0.45, r * 0.32)
        over(c, hi, np.clip(col * 1.3, 0, 1), 0.5)
    return c


# --------------------------------------------------------------------------
# Scenes
# --------------------------------------------------------------------------
def carved_wall(w=320, h=200, seed=3) -> np.ndarray:
    rng = np.random.default_rng(seed)
    c = base("sediment", w, h, seed, 0.95)
    arch = rounded_mask(w, h, (30, 14, w - 30, h - 10), 46)
    dark = base("dark_rock", w, h, seed + 1, 0.55, (1.0, .96, 1.05))
    blend_tex(c, arch, dark, 0.96, 1.0)
    # interior depth shading
    c *= (1 - blur(arch, 18)[..., None] * 0.15)
    stone_rim(c, arch, 0.6)
    # floor
    fy = int(h * 0.72)
    fm = np.zeros((h, w), np.float32)
    fm[fy:h, 30:w - 30] = arch[fy:h, 30:w - 30]
    blend_tex(c, fm, base("dark_rock", w, h, seed + 2, 0.75), 0.9)
    over(c, (np.abs(np.arange(h)[:, None] - fy) < 1.5) * fm, (0.9, .66, .4), .5)
    # pipe network
    pipe(c, [(46, 64), (118, 64), (118, 128), (236, 128), (236, 70),
             (282, 70)], 11)
    pipe(c, [(74, 60), (74, 132)], 8)
    pipe(c, [(150, 128), (150, 168)], 8)
    # lamp
    add_glow(c, 162, 44, 42, WARM, 0.32)
    over(c, ellipse_mask(w, h, 162, 42, 6, 6), (1.0, .9, .65), 1.0)
    add_glow(c, 162, 44, 9, (1.0, .85, .5), 0.55)
    # hanging cable
    pipe(c, [(162, 14), (162, 35)], 2, (0.2, .18, .18), (0.4, .38, .36),
         (0.1, .1, .1), rivets=False)
    rubble(c, rng, 18, int(h * .78), h - 4, "sediment", 7)
    return finish(c)


def platform_edge(w=320, h=200, seed=5) -> np.ndarray:
    rng = np.random.default_rng(seed)
    c = base("sediment", w, h, seed, 1.0)
    yy, xx = np.mgrid[0:h, 0:w].astype(np.float32)
    # cliff / void on the lower right
    d = (xx / w) * 0.42 + (yy / h) * 0.92
    void = smoothstep(0.60, 0.92, d)
    blend_tex(c, void, base("dark_rock", w, h, seed + 1, 0.30), 1.0)
    add_glow(c, w * .18, h * .10, 55, WARM, 0.16)
    # deck
    plank(c, (0, 104, 214, 126), True, seed)
    plank(c, (0, 126, 214, 140), True, seed + 1)
    # posts / braces
    for px in (18, 96, 176):
        plank(c, (px, 138, px + 11, 190), False, seed + px)
    pipe(c, [(20, 145), (96, 178)], 5, WOOD, WOOD_HI, WOOD_DK)
    pipe(c, [(176, 145), (108, 180)], 5, WOOD, WOOD_HI, WOOD_DK)
    # railing
    pipe(c, [(8, 104), (8, 44)], 4, WOOD, WOOD_HI, WOOD_DK)
    pipe(c, [(96, 104), (96, 48)], 4, WOOD, WOOD_HI, WOOD_DK)
    pipe(c, [(8, 50), (96, 54)], 3, (0.55, .48, .38), (0.8, .72, .6),
         (0.3, .26, .2), rivets=False)
    # hanging lamp
    pipe(c, [(150, 0), (150, 40)], 2, METAL_DK, METAL, METAL_DK, rivets=False)
    over(c, ellipse_mask(w, h, 150, 44, 7, 7), (1.0, .88, .6), 1.0)
    add_glow(c, 150, 44, 46, WARM, 0.30)
    add_glow(c, 150, 44, 10, (1.0, .9, .65), 0.55)
    rubble(c, rng, 26, int(h * .68), h - 3, "sediment", 6)
    return finish(c)


def ladder_shaft(w=320, h=200, seed=8) -> np.ndarray:
    rng = np.random.default_rng(seed)
    c = base("sediment", w, h, seed, 0.95)
    yy, xx = np.mgrid[0:h, 0:w].astype(np.float32)
    edge_noise = (fbm(w, rng, 4, 3) - 0.5) * 14
    centre = w * 0.5 + edge_noise[:h, :w]
    half = w * 0.17 + (fbm(w, rng, 3, 2)[:h, :w] - 0.5) * 10
    shaft = smoothstep(1.0, 0.88, np.abs(xx - centre) / np.maximum(half, 1))
    shaft *= smoothstep(0, 0.06 * h, yy) * smoothstep(1.0, 0.94, yy / h)
    depth = base("dark_rock", w, h, seed + 2, 0.30)
    blend_tex(c, shaft, depth, 1.0)
    # vertical depth gradient inside the shaft
    c *= (1 - shaft[..., None] * 0.25 * (yy / h)[..., None])
    stone_rim(c, shaft, 0.55)
    # ladder
    for lx in (int(w * .44), int(w * .56)):
        pipe(c, [(lx, 8), (lx, 192)], 4, WOOD, WOOD_HI, WOOD_DK, rivets=False)
    for ry in range(18, 196, 18):
        pipe(c, [(int(w * .44), ry), (int(w * .56), ry)], 3, WOOD, WOOD_HI,
             WOOD_DK, rivets=False)
    # top light + dust
    add_glow(c, w * .50, 4, 46, (1.0, .78, .46), 0.5)
    add_glow(c, w * .50, 30, 70, (1.0, .72, .38), 0.16)
    for _ in range(40):
        px, py = rng.integers(0, w), rng.integers(0, h)
        m = ellipse_mask(w, h, px, py, 1, 1)
        add_glow(c, px, py, 3, (1.0, .8, .5), 0.25)
    rubble(c, rng, 18, int(h * .84), h - 4, "sediment", 7)
    return finish(c)


def pipe_junction(w=320, h=200, seed=11) -> np.ndarray:
    rng = np.random.default_rng(seed)
    c = base("dark_rock", w, h, seed, 0.85, (1.02, 1.0, 1.08))
    # warm back light
    add_glow(c, w * .12, h * .30, 70, WARM, 0.18)
    # big pipes
    pipe(c, [(0, 58), (128, 58), (128, 128), (320, 128)], 20)
    pipe(c, [(214, 0), (214, 58)], 15)
    pipe(c, [(60, 58), (60, 0)], 12)
    pipe(c, [(128, 128), (128, 200)], 12)
    # flanges / junctions
    for q, r in (((128, 58), 16), ((214, 58), 13), ((60, 58), 11),
                 ((128, 128), 14), ((214, 128), 13)):
        over(c, ellipse_mask(w, h, q[0], q[1], r, r * .55), COPPER_DK, .9)
        over(c, ellipse_mask(w, h, q[0], q[1], r * .8, r * .4), COPPER, 1)
        over(c, ellipse_mask(w, h, q[0] - 2, q[1] - 3, r * .5, r * .22),
             COPPER_HI, .8)
    # valve wheel
    over(c, ellipse_mask(w, h, 214, 84, 20, 20), COPPER_DK, 1)
    over(c, ellipse_mask(w, h, 214, 84, 16, 16), (0.05, .04, .04), 1)
    for a in np.linspace(0, np.pi * 2, 6, endpoint=False):
        pipe(c, [(214, 84), (214 + 17 * np.cos(a), 84 + 17 * np.sin(a))], 3,
             COPPER, COPPER_HI, COPPER_DK, rivets=False)
    over(c, ellipse_mask(w, h, 214, 84, 6, 6), COPPER_HI, 1)
    # gauge
    over(c, ellipse_mask(w, h, 262, 78, 12, 12), METAL_DK, 1)
    over(c, ellipse_mask(w, h, 262, 78, 9, 9), (0.75, .66, .48), 1)
    pipe(c, [(262, 78), (267, 73)], 1, (0, 0, 0), (0, 0, 0), (0, 0, 0),
         rivets=False)
    add_glow(c, 262, 78, 8, (1.0, .7, .3), 0.2)
    # rivet lights / warm rim
    add_glow(c, 0, 40, 80, WARM, 0.18)
    add_glow(c, w, 160, 90, (0.3, .5, 1.0), 0.10)
    rubble(c, rng, 22, int(h * .86), h - 3, "dark_rock", 6)
    return finish(c)


def reservoir_tank(w=320, h=200, seed=14) -> np.ndarray:
    rng = np.random.default_rng(seed)
    c = base("sediment", w, h, seed, 0.95)
    niche = rounded_mask(w, h, (46, 6, w - 36, h - 8), 40)
    blend_tex(c, niche, base("dark_rock", w, h, seed + 1, 0.55), 1.0)
    stone_rim(c, niche, 0.55)
    # tank body
    body = rounded_mask(w, h, (104, 26, 228, 178), 20)
    banks = np.linspace(26, 178, 6)
    cyl = np.sin(np.clip((np.arange(w)[None, :] - 104) / 124, 0, 1) * np.pi)
    tank_shade = 0.55 + 0.55 * cyl
    tex = np.ones((h, w, 3), np.float32) * np.array([0.62, 0.38, 0.22])
    tex = tex * tank_shade[..., None]
    blend_tex(c, body, tex, 1.0)
    over(c, body, COPPER, 0.0)
    # vertical highlight
    hi = rounded_mask(w, h, (116, 30, 136, 174), 8)
    over(c, hi, COPPER_HI, 0.55)
    # bands + bolts
    for by in banks:
        bm = np.zeros((h, w), np.float32)
        bm[int(by):int(by) + 6, 100:232] = body[int(by):int(by) + 6, 100:232]
        over(c, bm, COPPER_DK, 0.85)
        over(c, np.roll(bm, -2, 0), COPPER_HI, 0.5)
    for bx in (114, 152, 190, 214):
        over(c, ellipse_mask(w, h, bx, int(by) + 3, 2, 2), COPPER_HI, 0.9)
    # sight glass with glowing liquid
    glass = rounded_mask(w, h, (201, 56, 211, 126), 5)
    over(c, glass, (0.02, .12, .16), 1.0)
    fill = rounded_mask(w, h, (203, 84, 209, 123), 3)
    over(c, fill, (0.15, .78, .92), 1.0)
    add_glow(c, 205, 108, 24, (0.15, .85, 1.0), 0.55)
    over(c, rounded_mask(w, h, (204, 96, 207, 120), 2), (0.85, 1.0, 1.0), .8)
    # pipes + valve
    pipe(c, [(0, 152), (104, 152)], 10)
    pipe(c, [(228, 96), (w, 96)], 9)
    pipe(c, [(58, 152), (58, 190)], 8)
    over(c, ellipse_mask(w, h, 58, 152, 12, 8), COPPER_DK, 1)
    add_glow(c, 108, 24, 55, WARM, 0.18)
    rubble(c, rng, 16, int(h * .84), h - 4, "sediment", 7)
    return finish(c)


def crystal_pocket(w=320, h=200, seed=17) -> np.ndarray:
    rng = np.random.default_rng(seed)
    c = base("dark_rock", w, h, seed, 0.8, (1.02, .98, 1.1))
    cav = ellipse_mask(w, h, w * .52, h * .55, w * .30, h * .34)
    cav = np.clip(cav + blur(ellipse_mask(w, h, w * .44, h * .50,
                                          w * .18, h * .20), 8) * .5, 0, 1)
    blend_tex(c, cav, base("crystal", w, h, seed + 1, 0.55), 0.85)
    # rubble floor
    rubble(c, rng, 50, int(h * .58), h - 4, "crystal", 9)
    # crystals
    e = np.zeros((h, w, 3), np.float32)
    for cx, cy, hh, ww in ((118, 142, 96, 46), (196, 150, 80, 40),
                           (156, 160, 66, 34), (242, 158, 54, 28),
                           (88, 160, 44, 22)):
        _stamp_crystal(c, np.zeros((h, w), np.float32), e, max(w, h),
                       cx, cy, hh, ww, rng, _crystal_spec())
    c += e * 0.16
    add_glow(c, 160, 140, 90, (0.85, .25, 1.0), 0.22)
    add_glow(c, 120, 150, 36, (0.2, .9, 1.0), 0.25)
    add_glow(c, w * .5, h * .12, 80, (0.25, .45, .9), 0.10)
    # warm miner's lamp on the left wall, opposite the cool crystal bloom
    add_glow(c, w * .13, h * .22, 62, (1.0, .55, .18), 0.42)
    over(c, ellipse_mask(w, h, w * .13, h * .22, 9, 9), (0.05, .03, .02), 0.9)
    over(c, ellipse_mask(w, h, w * .13, h * .22, 6, 6), (1.0, .78, .38), 1.0)
    add_glow(c, w * .13, h * .22, 14, (1.0, .85, .55), 0.55)
    return finish(c)


def _crystal_spec():
    from .core import MATERIAL_SPECS
    return MATERIAL_SPECS["crystal"]


def waterfall_basin(w=320, h=200, seed=20) -> np.ndarray:
    rng = np.random.default_rng(seed)
    c = base("sediment", w, h, seed, 0.95)
    yy, xx = np.mgrid[0:h, 0:w].astype(np.float32)
    # cliff lip
    lip = h * 0.30 + (fbm(w, rng, 4, 4)[:h, :w] - 0.5) * 18
    top = smoothstep(lip + 2, lip - 2, yy)
    blend_tex(c, top, base("sediment", w, h, seed + 1, 0.75), 0.55)
    # deep shadowed recess under the lip (reads as a dark cave mouth)
    recess = np.zeros((h, w), np.float32)
    recess[int(h * .28):int(h * .40), :] = 1.0
    recess = blur(recess, 5.0) * 0.92
    over(c, recess, (0.012, 0.018, 0.030), 0.95)
    # basin
    water = smoothstep(h * 0.72, h * 0.74, yy) * smoothstep(0.02, 0.10, xx / w) \
        * smoothstep(0.98, 0.90, xx / w)
    blend_tex(c, water, base("water", w, h, seed + 2, 1.0), 0.95)
    add_glow(c, w * .5, h * .84, 70, (0.15, .75, 1.0), 0.28)
    # fall column with ragged silhouette
    xc = w * .50 + (fbm(w, rng, 5, 3)[:h, :w] - 0.5) * 7
    fall = smoothstep(16, 10, np.abs(xx - xc)) * smoothstep(8, 22, yy) * \
        smoothstep(h * 0.80, h * 0.70, yy)
    fall = fall * (0.7 + 0.3 * fbm(w, rng, 24, 3)[:h, :w])
    blend_tex(c, fall, base("water", w, h, seed + 3, 0.85), 0.92)
    add_glow(c, w * .5, h * .40, 22, (0.4, .9, 1.0), 0.22)
    add_glow(c, w * .5, h * .72, 34, (0.3, .85, 1.0), 0.24)
    # foam
    foam = smoothstep(h * .77, h * .73, yy) * (0.4 + 0.8 * fbm(w, rng, 22, 3)
                                              [:h, :w])
    over(c, np.clip(foam * (np.abs(xx - w * .5) < 74), 0, 1), (0.85, 0.98, 1.0),
         0.42)
    # rim rocks + moss
    for _ in range(18):
        sx = int(rng.choice([rng.integers(0, 92), rng.integers(228, w)]))
        sy = int(rng.integers(int(h * .30), int(h * .44)))
        r = rng.uniform(4, 9)
        m = ellipse_mask(w, h, sx, sy, r, r * .7)
        over(c, m, PALETTE_RGB['sediment'][rng.integers(2, 6)] * .85, .95)
        over(c, ellipse_mask(w, h, sx - 2, sy - 2, r * .5, r * .3),
             (0.95, .8, .6), .4)
    add_glow(c, w * .5, h * .05, 50, (1.0, .85, .55), 0.12)
    return finish(c)


# --------------------------------------------------------------------------
def render_module(name: str, w: int = 320, h: int = 200, seed: int = 3):
    fn = {
        "carved_wall": carved_wall,
        "platform_edge": platform_edge,
        "ladder_shaft": ladder_shaft,
        "pipe_junction": pipe_junction,
        "reservoir_tank": reservoir_tank,
        "crystal_pocket": crystal_pocket,
        "waterfall_basin": waterfall_basin,
    }[name]
    return fn(w, h, seed)
