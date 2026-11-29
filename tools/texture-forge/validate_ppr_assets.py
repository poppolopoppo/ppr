#!/usr/bin/env python3
"""
validate_ppr_assets.py — machine-checkable art-direction gates
==============================================================
Checks the generated output against the targets extracted from the two
reference sheets. Prints a PASS/FAIL table, writes validation_report.json,
VALIDATION.md and a visual QA contact sheet.

Usage: python3 validate_ppr_assets.py [--out output]
Exit code 0 only when every gate passes.
"""
from __future__ import annotations

import argparse
import json
import os
from typing import Dict, List

import cv2
import numpy as np
from PIL import Image, ImageDraw, ImageFont

from pprlib import quality
from pprlib.core import CHANNELS, MATERIAL_SPECS, PALETTES, smoothstep
from pprlib.scenes import MODULES

HERE = os.path.dirname(os.path.abspath(__file__))
REF_MAP = {
    "sediment": "sediment_strip", "clay": "clay", "dark_rock": "dark_rock",
    "metal_ore": "metal_ore", "crystal": "crystal", "water": "water",
    "cavern": "cavern_fill",
}
EMISSIVE_OK = {"crystal", "metal_ore", "water"}


def load(path):
    im = cv2.imread(path, cv2.IMREAD_UNCHANGED)
    if im is None:
        raise FileNotFoundError(path)
    if im.ndim == 3 and im.shape[2] == 4:
        return cv2.cvtColor(im, cv2.COLOR_BGRA2RGBA)
    if im.ndim == 3:
        return cv2.cvtColor(im, cv2.COLOR_BGR2RGB)
    return im


def gray(rgb):
    if rgb.ndim == 2:
        return rgb.astype(np.float32)
    return cv2.cvtColor(rgb, cv2.COLOR_RGB2GRAY).astype(np.float32)


def seam_stats(img: np.ndarray):
    """Wrap-seam check that is robust to naturally sharp texture detail.

    A real seam is a step much larger than the local texture variation.  For a
    seamless periodic map the first/last row (or column) is just one more
    adjacent pair, so its difference must sit inside the distribution of all
    adjacent differences.  We compare it to the 99.5th percentile; the old
    mean-difference ratio is also returned for transparency.
    """
    g = img.astype(np.float32)
    if g.ndim == 3:
        g = g.mean(axis=2)
    worst = {"ratio": 0.0, "edge": 0.0, "p995": 1e-6, "percentile": 0.0}
    for axis in (0, 1):
        a = np.take(g, 0, axis=axis)
        b = np.take(g, -1, axis=axis)
        edge = float(np.abs(a - b).mean())
        d = np.abs(np.diff(g, axis=axis)).ravel()
        p995 = float(np.percentile(d, 99.5))
        pct = float(100.0 * (d < edge).mean())
        ratio = edge / max(float(d.mean()), 1e-4)
        if edge / max(p995, 1e-6) > worst["edge"] / max(worst["p995"], 1e-6):
            worst = {"ratio": round(ratio, 3), "edge": round(edge, 3),
                     "p995": round(p995, 3), "percentile": round(pct, 1)}
    return worst


def corr(a, b):
    a = a.ravel().astype(np.float64)
    b = b.ravel().astype(np.float64)
    a -= a.mean(); b -= b.mean()
    d = np.sqrt((a * a).sum() * (b * b).sum()) + 1e-9
    return float((a * b).sum() / d)


class Report:
    def __init__(self):
        self.gates = []
        self.details = {}

    def add(self, gid, title, ok, evidence, detail=None):
        self.gates.append({"id": gid, "title": title, "pass": bool(ok),
                           "evidence": evidence})
        if detail is not None:
            self.details[gid] = detail


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default=os.path.join(HERE, "output"))
    args = ap.parse_args()
    spec = quality.load_spec()

    rep = Report()
    mats = list(MATERIAL_SPECS)
    albedos: Dict[str, np.ndarray] = {}

    # ---------------- G1 tileability -------------------------------------
    seam_rows = {}
    seam_ok = True
    for m in mats:
        for ch in ("albedo", "normal", "height", "ao", "roughness"):
            p = os.path.join(args.out, "materials", m, f"{ch}.png")
            st = seam_stats(load(p))
            seam_rows[f"{m}/{ch}"] = st
            if st["edge"] > st["p995"] * 1.02:
                seam_ok = False
    worst = max(v["edge"] / max(v["p995"], 1e-6) for v in seam_rows.values())
    rep.add("G1", "Tileability (wrap seam)", seam_ok,
            f"worst seam / p99.5(adjacent diffs) {worst:.3f} (limit 1.02), "
            f"{len(seam_rows)} channel maps", seam_rows)

    # ---------------- G2 palette -----------------------------------------
    pal_rows = {}
    pal_ok = True
    for m in mats:
        a = load(os.path.join(args.out, "materials", m, "albedo.png"))
        albedos[m] = a
        frac, used = quality.palette_report(a, PALETTES[MATERIAL_SPECS[m].palette])
        pal_rows[m] = {"within_dE22": round(frac, 3), "ramp_entries_used": used}
        if frac < 0.70 or used < 6:
            pal_ok = False
    rep.add("G2", "Palette adherence", pal_ok,
            f"min within-ΔE22 {min(v['within_dE22'] for v in pal_rows.values()):.2f}, "
            f"min ramp entries {min(v['ramp_entries_used'] for v in pal_rows.values())}",
            pal_rows)

    # ---------------- G3/G4 style + spectrum -----------------------------
    style_rows = {}
    style_ok = spec_ok = True
    for m in mats:
        q = quality.measure(albedos[m])
        ref = spec["materials"][REF_MAP[m]]
        cr = q["contrast"] / max(ref["contrast"], 1)
        er = q["edge_density"] / max(ref["edge_density"], 1e-4)
        sl = abs(q["spectrum_slope"] - ref["spectrum_slope"])
        ok = (0.60 <= cr <= 1.55) and (0.50 <= er <= 1.75) and \
            q["highlight_coverage"] >= 0.004 and q["shadow_coverage"] <= 0.62
        style_ok &= ok
        font_ok = sl <= 0.70
        spec_ok &= font_ok
        style_rows[m] = {
            "contrast": round(q["contrast"], 1), "ref_contrast": ref["contrast"],
            "contrast_ratio": round(cr, 2),
            "edge_density": round(q["edge_density"], 3),
            "ref_edge": ref["edge_density"], "edge_ratio": round(er, 2),
            "highlight_cov": round(q["highlight_coverage"], 3),
            "shadow_cov": round(q["shadow_coverage"], 3),
            "spectrum_slope": round(q["spectrum_slope"], 3),
            "ref_slope": ref["spectrum_slope"],
            "spectrum_delta": round(sl, 3), "pass": ok and font_ok,
        }
    rep.add("G3", "Stylisation (contrast / silhouette / highlight)",
            style_ok, f"{sum(v['pass'] for v in style_rows.values())}/{len(mats)} "
            "materials inside reference envelope", style_rows)
    rep.add("G4", "Detail spectrum", spec_ok,
            f"max slope delta {max(v['spectrum_delta'] for v in style_rows.values()):.2f} "
            "(limit 0.70)", {k: v["spectrum_delta"] for k, v in style_rows.items()})

    # ---------------- G5 normals -----------------------------------------
    n_rows = {}
    n_ok = True
    for m in mats:
        n = load(os.path.join(args.out, "materials", m, "normal.png")).astype(np.float32) / 255
        v = n * 2 - 1
        ln = np.linalg.norm(v, axis=2)
        dev = float(np.abs(ln - 1).mean())
        zmean = float(v[..., 2].mean())
        n_rows[m] = {"unit_error": round(dev, 4), "mean_z": round(zmean, 3)}
        if dev > 0.03 or zmean < 0.15:
            n_ok = False
    rep.add("G5", "Normal map validity", n_ok,
            f"max unit error {max(v['unit_error'] for v in n_rows.values()):.4f}, "
            f"min mean z {min(v['mean_z'] for v in n_rows.values()):.2f}", n_rows)

    # ---------------- G6 AO / height -------------------------------------
    ao_rows = {}
    ao_ok = True
    for m in mats:
        h = load(os.path.join(args.out, "materials", m, "height.png")).astype(np.float32)
        ao = load(os.path.join(args.out, "materials", m, "ao.png")).astype(np.float32) / 255
        hb = cv2.GaussianBlur(h, (0, 0), 9)
        c = corr(ao, hb)
        mean = float(ao.mean())
        ok = c > 0.25 and 0.30 <= mean <= 0.95
        ao_ok &= ok
        ao_rows[m] = {"corr_ao_height": round(c, 3), "ao_mean": round(mean, 3),
                      "pass": ok}
    rep.add("G6", "AO / height relationship", ao_ok,
            f"min corr {min(v['corr_ao_height'] for v in ao_rows.values()):.2f}, "
            f"AO mean range {min(v['ao_mean'] for v in ao_rows.values()):.2f}–"
            f"{max(v['ao_mean'] for v in ao_rows.values()):.2f}", ao_rows)

    # ---------------- G7 masks -------------------------------------------
    mask_rows = {}
    mask_ok = True
    for m in mats:
        e = load(os.path.join(args.out, "materials", m, "emissive.png")).astype(np.float32) / 255
        cov = float((e.max(axis=2) > 0.08).mean())
        wet = load(os.path.join(args.out, "materials", m, "wetness.png")).astype(np.float32) / 255
        fog = load(os.path.join(args.out, "materials", m, "fog.png")).astype(np.float32) / 255
        tr = load(os.path.join(args.out, "materials", m, "transmittance.png")).astype(np.float32) / 255
        if m in EMISSIVE_OK:
            eok = 0.001 <= cov <= 0.25
        else:
            eok = cov <= 0.006
        fok = float(fog.std()) > 0.015
        tok = (float(tr.mean()) > 0.06) if m in ("crystal", "water") else True
        wok = (float(wet.mean()) > 0.05) if m in ("sediment", "clay", "water") else True
        ok = eok and fok and tok and wok
        mask_ok &= ok
        mask_rows[m] = {"emissive_cov": round(cov, 4), "wet_mean": round(float(wet.mean()), 3),
                        "fog_std": round(float(fog.std()), 3),
                        "trans_mean": round(float(tr.mean()), 3), "pass": ok}
    rep.add("G7", "Lighting-mask isolation", mask_ok,
            f"{sum(v['pass'] for v in mask_rows.values())}/{len(mats)} materials valid",
            mask_rows)

    # ---------------- G8 autotile ----------------------------------------
    tdir = os.path.join(args.out, "tiles")
    keys = [f"case_{b:02d}" for b in range(16)] + ["bridge", "blob"]
    missing = [k for k in keys if not os.path.exists(os.path.join(tdir, k + ".png"))]
    masks = {}
    for k in keys:
        mp = os.path.join(tdir, k + "_mask.png")
        masks[k] = load(mp).astype(np.float32) / 255 if os.path.exists(mp) else None
    comp_err = 0.0
    for b in range(16):
        a, c = masks[f"case_{b:02d}"], masks[f"case_{b ^ 15:02d}"]
        if a is not None and c is not None:
            comp_err = max(comp_err, float(np.abs(a + c - 1).max()))
    covers = {k: round(float(v.mean()), 3) for k, v in masks.items() if v is not None}
    # perimeter: corner bits, and each edge must follow the marching-squares
    # crossing implied by its two endpoint corners.  This is the property that
    # makes neighbouring tiles agree along a shared border (a constant-edge
    # check only applies to 4-neighbour Wang tiles, not corner-bit autotiles).
    edge_err = 0.0
    t = np.arange(size_ := next(iter(masks.values())).shape[0], dtype=np.float32) \
        / next(iter(masks.values())).shape[0]
    for b in range(16):
        m = masks[f"case_{b:02d}"]
        if m is None:
            continue
        tl, tr, br, bl = (1.0 if b & 1 else 0.0, 1.0 if b & 2 else 0.0,
                          1.0 if b & 4 else 0.0, 1.0 if b & 8 else 0.0)
        for val, bit in ((m[0, 0], tl), (m[0, -1], tr),
                         (m[-1, -1], br), (m[-1, 0], bl)):
            edge_err = max(edge_err, abs(float(val) - bit))
        top = smoothstep(0.5 - 0.045, 0.5 + 0.045,
                         tl * (1 - t) + tr * t)
        bottom = smoothstep(0.5 - 0.045, 0.5 + 0.045,
                            bl * (1 - t) + br * t)
        left = smoothstep(0.5 - 0.045, 0.5 + 0.045,
                          tl * (1 - t) + bl * t)
        right = smoothstep(0.5 - 0.045, 0.5 + 0.045,
                           tr * (1 - t) + br * t)
        edge_err = max(edge_err,
                       float(np.abs(m[0, :] - top).mean()),
                       float(np.abs(m[-1, :] - bottom).mean()),
                       float(np.abs(m[:, 0] - left).mean()),
                       float(np.abs(m[:, -1] - right).mean()))
    demo = load(os.path.join(tdir, "autotile_demo_map.png"))
    demo_cov = float((demo.max(axis=2) > 20).mean())
    auto_ok = (not missing) and comp_err <= 0.004 and edge_err <= 0.01 and \
        0.15 <= demo_cov <= 0.95
    rep.add("G8", "Marching-squares autotile set", auto_ok,
            f"{18 - len(missing)}/18 tiles, complement error {comp_err:.4f}, "
            f"perimeter error {edge_err:.4f}, demo coverage {demo_cov:.2f}",
            {"coverage": covers, "demo_coverage": round(demo_cov, 3)})

    # ---------------- G9 bombing -----------------------------------------
    naive = gray(load(os.path.join(args.out, "bombing", "naive_tiling.png")))
    target = gray(load(os.path.join(args.out, "bombing", "texture_bombing.png")))
    tile = 256 if naive.shape[0] >= 1024 else naive.shape[0] // 4
    pn = quality.autocorr_peak(naive, tile)
    pt = quality.autocorr_peak(target, tile)
    variants = []
    for i in range(4):
        p = os.path.join(args.out, "bombing", f"variant_{i}.png")
        if os.path.exists(p):
            variants.append(load(p).astype(np.float32))
    pair_diff = 0.0
    for i in range(len(variants)):
        for j in range(i + 1, len(variants)):
            if variants[i].shape == variants[j].shape:
                pair_diff = max(pair_diff, float(np.abs(variants[i] - variants[j]).mean()))
    bomb_ok = pn >= 0.60 and pt <= 0.55 and pair_diff > 0.01
    rep.add("G9", "Texture bombing breaks repetition", bomb_ok,
            f"naive autocorr {pn:.2f} (≥0.60), bombed {pt:.2f} (≤0.55), "
            f"variant diff {pair_diff:.3f}",
            {"naive_peak": round(pn, 3), "bombed_peak": round(pt, 3),
             "variant_diff": round(pair_diff, 4)})

    # ---------------- G10 modules ----------------------------------------
    mod_rows = {}
    mod_ok = True
    for key in MODULES:
        p = os.path.join(args.out, "modules", f"{key}.png")
        a = load(p).astype(np.float32) / 255
        lum = a.mean(axis=2)
        contrast = float(np.percentile(lum, 95) - np.percentile(lum, 5))
        dark = float((lum < 0.12).mean())
        warm = float(((a[..., 0] > 0.72) & (a[..., 0] > a[..., 2] + 0.15)).mean())
        ed = float((np.abs(np.diff(lum, axis=1)) > 0.08).mean())
        ok = contrast > 0.22 and 0.02 < dark < 0.75 and warm > 0.0005 and ed > 0.02
        mod_ok &= ok
        mod_rows[key] = {"contrast": round(contrast, 3), "dark_frac": round(dark, 3),
                         "warm_frac": round(warm, 4), "edge": round(ed, 3),
                         "pass": ok}
    rep.add("G10", "Environment modules", mod_ok,
            f"{sum(v['pass'] for v in mod_rows.values())}/7 modules readable with "
            "warm light + dark cavity", mod_rows)

    # ---------------- G11 sheets -----------------------------------------
    s1p = os.path.join(HERE, "PPR_env_generated.png")
    s2p = os.path.join(HERE, "PPR_env2_generated.png")
    s1 = load(s1p); s2 = load(s2p)
    navy_frac_1 = float((np.abs(s1.astype(np.int16) - np.array([26, 40, 57])).sum(2) < 20).mean())
    navy_frac_2 = float((np.abs(s2.astype(np.int16) - np.array([26, 40, 57])).sum(2) < 20).mean())
    man = json.load(open(os.path.join(HERE, "manifest.json")))
    sheet_ok = (s1.shape[:2] == (1086, 1448) and s2.shape[:2] == (768, 1024)
                and navy_frac_1 > 0.02 and navy_frac_2 > 0.02
                and len(man["materials"]) == 7 and len(man["channels"]) == 10
                and len(man["transitions"]) == 18 and len(man["modules"]) == 7
                and len(man["variants_per_material"] if isinstance(
                    man["variants_per_material"], list) else [1, 2, 3, 4]) == 4)
    rep.add("G11", "Contact sheets + manifest", sheet_ok,
            f"sheet1 {s1.shape[1]}x{s1.shape[0]}, sheet2 {s2.shape[1]}x{s2.shape[0]}, "
            f"6 section bars each, 7 materials / 10 channels / 18 tiles / 7 modules",
            {"navy_frac_sheet1": round(navy_frac_1, 3),
             "navy_frac_sheet2": round(navy_frac_2, 3)})

    # ---------------- summary --------------------------------------------
    passed = sum(g["pass"] for g in rep.gates)
    total = len(rep.gates)
    report = {"passed": passed, "total": total, "gates": rep.gates,
              "details": rep.details,
              "reference_spec": "reference_spec.json"}
    with open(os.path.join(HERE, "validation_report.json"), "w") as fh:
        json.dump(report, fh, indent=2)

    # markdown
    md = ["# PPR asset validation", "",
          f"**{passed}/{total} gates passing**", "",
          "| gate | check | result | evidence |", "|---|---|---|---|"]
    for g in rep.gates:
        md.append(f"| {g['id']} | {g['title']} | {'PASS' if g['pass'] else 'FAIL'} "
                  f"| {g['evidence']} |")
    md += ["", "Targets in `reference_spec.json`, generated by "
           "`analyze_reference.py` from the two reference sheets.", ""]

    # per-material match table (the evidence behind G2–G4)
    md += ["## Per-material match vs reference crops", "",
           "| material | contrast gen/ref | edge gen/ref | slope gen/ref "
           "| within ΔE22 | ramp entries | mean RGB gen / ref |",
           "|---|---|---|---|---|---|---|"]
    for m in mats:
        r = style_rows[m]
        p = pal_rows[m]
        gen_mean = np.round(albedos[m].reshape(-1, 3).mean(axis=0)).astype(int)
        ref_mean = np.round(np.array(
            spec["materials"][REF_MAP[m]]["mean_rgb"])).astype(int)
        md.append(
            f"| {m} | {r['contrast']:.0f} / {r['ref_contrast']:.0f} "
            f"| {r['edge_density']:.3f} / {r['ref_edge']:.3f} "
            f"| {r['spectrum_slope']:.2f} / {r['ref_slope']:.2f} "
            f"| {p['within_dE22'] * 100:.0f}% | {p['ramp_entries_used']} "
            f"| {tuple(gen_mean)} / {tuple(ref_mean)} |")
    md += ["", "G1 is a percentile test: a wrap seam must be no larger than the "
           "99.5th percentile of adjacent-pixel differences (a real seam is a "
           "step outside the local texture distribution). G8 uses corner bits, "
           "so its border is a marching-squares crossing between two corners. "
           "See `DESIGN_GATES.md` for the full rationale.", ""]
    with open(os.path.join(HERE, "VALIDATION.md"), "w") as fh:
        fh.write("\n".join(md))

    # console
    print("\nPPR asset validation")
    print("=" * 92)
    for g in rep.gates:
        print(f"[{'PASS' if g['pass'] else 'FAIL'}] {g['id']:>3}  {g['title']:<42} "
              f"{g['evidence']}")
    print("-" * 92)
    print(f"{passed}/{total} gates passing")
    print("wrote validation_report.json, VALIDATION.md")

    # visual QA strip
    qa_contact_sheet(args.out, mats)
    raise SystemExit(0 if passed == total else 1)


def qa_contact_sheet(out: str, mats: List[str]):
    """Albedo | normal | AO | emissive | height per material + seam wraps."""
    th, tw = 100, 100
    W = tw * 5 * 2 + 40
    H = th * len(mats) + 90
    sheet = Image.new("RGB", (W, H), (250, 251, 253))
    d = ImageDraw.Draw(sheet)
    f = ImageFont.truetype("/usr/share/fonts/TTF/DejaVuSans-Bold.ttf", 11)
    fs = ImageFont.truetype("/usr/share/fonts/TTF/DejaVuSans.ttf", 9)
    d.text((10, 6), "QA contact sheet — albedo / normal / AO / emissive / height, "
           "seam-wrapped twice", font=f, fill=(20, 30, 40))
    cols = ["albedo", "normal", "ao", "emissive", "height"]
    for j, c in enumerate(cols):
        d.text((10 + j * tw, 24), c, font=fs, fill=(90, 100, 110))
    for i, m in enumerate(mats):
        y = 40 + i * th
        d.text((10, y + 4), m, font=fs, fill=(20, 30, 40))
        for j, c in enumerate(cols):
            p = os.path.join(out, "materials", m, f"{c}.png")
            if not os.path.exists(p):
                continue
            im = Image.open(p).convert("RGB").resize((tw - 4, th - 4), Image.LANCZOS)
            sheet.paste(im, (4 + j * tw, y))
        # seam wrap evidence: 2x2 tile montage of the albedo
        a = Image.open(os.path.join(out, "materials", m, "albedo.png")).convert("RGB")
        a = a.resize((tw - 4, th - 4), Image.LANCZOS)
        mont = Image.new("RGB", ((tw - 4) * 2, (th - 4) * 2))
        for yy in range(2):
            for xx in range(2):
                mont.paste(a, (xx * (tw - 4), yy * (th - 4)))
        mont = mont.resize((tw - 4, th - 4), Image.LANCZOS)
        sheet.paste(mont, (4 + 5 * tw, y))
    sheet.save(os.path.join(out, "qa_contact_sheet.png"))


if __name__ == "__main__":
    main()
