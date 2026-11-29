"""Frozen, same-input display-only comparison. Run with Python 3, NumPy, Pillow."""
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw

import buried
from publication_capture import CAP, OUTER, Y, load
from screen_probe_trial import Receiver, Sites, bilerp


HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[3]
MODES = ("raw", "spatial", "side", "luma", "distance")


def guides(flags):
    # All seals in these two fixtures are 9x9, identically aligned/materialed.
    # Recover distances and side composition from the *dump*, not from colour.
    dx = ((flags & 2047) ^ 1024) - 1024
    dy = (((flags >> 11) & 2047) ^ 1024) - 1024
    dist = np.hypot(dx, dy)
    axes = (flags >> 22) & 15
    assert np.all(flags & (1 << 26)) and np.all(dist > 0)
    side = np.stack((dx < 0, dx > 0, dy < 0, dy > 0), axis=-1)
    box = buried.box
    return (np.round(box(dist[..., None])[..., 0]*8)/8,
            box((axes != 0)[..., None])[..., 0] > 0,
            box(side.astype(float)))


def filtered(rgb, guide, mode):
    """One read-only input, 3x3 spatial Gaussian, pin exposed output probes.

    Input patch contains only homogeneous dense probes; the surrounding ring
    of ineligible/mixed probes is omitted rather than clamped or duplicated.
    """
    distance, pinned, sides = guide
    result = rgb.copy()
    if mode == "raw":
        return result
    log_y = np.log2(np.maximum(rgb @ Y, 2**-12))
    for y, x in np.ndindex(distance.shape):
        if pinned[y, x]:
            continue
        total = 0.
        value = np.zeros(3)
        for j in range(max(0,y-1), min(distance.shape[0],y+2)):
            for i in range(max(0,x-1), min(distance.shape[1],x+2)):
                penalty = (x-i)**2 + (y-j)**2
                if mode == "side" and np.any(sides[y,x] != sides[j,i]):
                    continue
                if mode == "luma":
                    penalty += ((log_y[y,x]-log_y[j,i])/.35)**2
                if mode == "distance":
                    penalty += ((distance[y,x]-distance[j,i])/2)**2
                weight = np.exp(-penalty/2)
                value += weight*rgb[j,i]
                total += weight
        result[y,x] = value/total
    return result


def native_trial(old, probes, guide):
    base = probes[:4,:4] * buried.Y0
    np.testing.assert_array_equal(base, buried.publish(old))
    # Re-evaluate the unchanged bilinear reader at native cell centres with
    # four valid dense taps or zero-weight neighbours (common central area).
    y,x = np.indices((9,9))
    idx = np.arange(81).reshape(9,9)
    edges = np.concatenate([np.stack((a,b),-1).reshape(-1,2) for a,b in
                            ((idx[:-1],idx[1:]),(idx[:,:-1],idx[:,1:]))])
    edges = edges[((x.ravel()[edges] >= 1) & (x.ravel()[edges] <= 6) &
                   (y.ravel()[edges] >= 1) & (y.ravel()[edges] <= 6)).all(axis=1)]
    switch = np.diff(buried.side.ravel()[edges], axis=1)[:,0] != 0
    print("native switch/same", *buried.steps(old)[:2], "; displayed interior pairs", switch.sum(), (~switch).sum())
    for mode in MODES:
        radiance = filtered(base, guide, mode)
        packed = buried.hdrq(radiance/buried.Y0)*buried.Y0
        samples = bilerp(packed, (x.ravel()-.5)/2, (y.ravel()-.5)/2) @ Y
        jumps = abs(np.diff(samples[edges], axis=1)[:,0])
        print(mode, "display at native centres switch/same", *(f"{np.median(a):.6f}" for a in
              (jumps[switch], jumps[~switch])))


def stripe_trial():
    # One genuinely shadowed probe in a uniform-material, constant-depth row.
    # A material/role discontinuity would exclude the foreign taps instead.
    rgb = np.full((5,7,3), .4)
    rgb[:,3] = .05
    guide = (np.ones((5,7)), np.zeros((5,7), bool), np.zeros((5,7,4)))
    for mode in MODES:
        line = filtered(rgb,guide,mode)[2,:,0]
        print(mode, "contact centre, adjacent lit, contrast retained",
              *(f"{v:.6f}" for v in (line[3],line[2],(line[2]-line[3])/.35)))


def pose_trial(stamp, origin, zoom, guide):
    camera = 3*np.array(origin)
    scale = 120/zoom
    path, = CAP.glob(f"*{stamp}*.png")
    rgb = load(path)[::2,::2].astype(float)/255
    rgb = np.where(rgb<=.04045, rgb/12.92, ((rgb+.055)/1.055)**2.4)
    sites = Sites(camera,scale,stamp)
    fields = Receiver(rgb,camera,scale).fields
    x = camera[0]+(2*np.arange(640)+1)/scale
    y = camera[1]+(719-2*np.arange(360))/scale
    panels = []
    for mode in MODES:
        image = rgb.copy()
        contrasts = []
        crops = []
        for (cx,cy), field in zip(OUTER,fields):
            u,v = x-cx+4.5,y-cy+4.5
            select_x,select_y = (u>=0)&(u<9),(v>=0)&(v<9)
            xx,yy = np.meshgrid(u[select_x],v[select_y])
            dense = field[1:5,1:5]
            delta = np.zeros_like(field)
            delta[1:5,1:5] = filtered(dense,guide,mode)-dense
            indices = np.ix_(select_y,select_x)
            change = bilerp(delta,(xx.ravel()+1)/2,(yy.ravel()+1)/2).reshape(*xx.shape,3)
            patch = (rgb[indices]+change).clip(0,1)
            image[indices] = patch
            core = (xx>1)&(xx<7)&(yy>1)&(yy<7)
            def span(a):
                return np.ptp(np.percentile((a@Y)[core], [5,95]))
            contrasts.append(span(patch)/span(rgb[indices]))
            srgb = np.where(patch<.0031308,12.92*patch,1.055*patch**(1/2.4)-.055)
            crops.append(Image.fromarray(np.rint(srgb*255).astype("uint8")).resize((72,72),Image.Resampling.NEAREST))
        samples = image.reshape(-1,3)[sites.ids] @ Y
        knees = [np.percentile(abs(samples[a[:,0]]+samples[a[:,2]]-2*samples[a[:,1]])/2,95)
                 for a in sites.chords]
        rings = [np.linalg.norm(b@((samples[a]*w).sum(1))) for a,w,b in sites.rings]
        print(stamp, mode, "knee line/mid, A8, eight face contrast min/max",
              *(f"{a:.6f}" for a in (*knees,*rings,min(contrasts),max(contrasts))))
        panels.append(crops)
    return panels


if __name__ == "__main__":
    native, flags, probes = buried.parse(ROOT/"out/diagnostics/hrc-opaque-native/nw-seal-native-and-ch.txt")
    guide = guides(flags)
    assert guide[1].sum() == 7
    native_trial(native, probes, guide)
    stripe_trial()
    sheet = Image.new("RGB",(660,2*(20+len(MODES)*72)),(32,32,32))
    text = ImageDraw.Draw(sheet)
    top = 0
    for stamp,origin,zoom in (("020831",(273.113,170.238),19.619),("200942",(283.363,178.386),11.756)):
        text.text((4,top),f"{stamp}   inverse-sRGB fitted-light comparison: W, SW, S, SE, E, NE, N, NW")
        top += 20
        for mode,crops in zip(MODES,pose_trial(stamp,origin,zoom,guide)):
            text.text((4,top+28),mode)
            for i,crop in enumerate(crops):
                sheet.paste(crop,(80+i*72,top))
            top += 72
    sheet.save(HERE/"bilateral-grid.png")
