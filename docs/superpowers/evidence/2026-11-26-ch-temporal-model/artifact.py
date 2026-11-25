"""Measure original pixels, not annotations. Default: use lossless bundled ROI atlas."""
from pathlib import Path
import argparse
import hashlib
import numpy as np
from PIL import Image, ImageDraw

D = Path(__file__).resolve().parent
CELL = 720/(2*5.838)*.333333
RIGHT = (966, 240, 1272, 522)
GAP = (270, 684, 744, 720)
LUMA = np.array([.2126, .7152, .0722])


def image_data(source=None):
    atlas = D/'shadow-rois.png'
    if source:
        im = Image.open(source).convert('RGB')
        assert im.size == (1280, 720)
        a = Image.new('RGB', (474, 318))
        a.paste(im.crop(RIGHT), (0, 0))
        a.paste(im.crop(GAP), (0, 282))
        a.save(atlas)
    a = np.array(Image.open(atlas).convert('RGB'))
    return a[:282, :306], a[282:318]


def luminance(rgb):
    s = rgb.astype(float)/255
    return np.where(s <= .04045, s/12.92, ((s+.055)/1.055)**2.4) @ LUMA


def block_stats(rgb, name):
    Y = luminance(rgb)
    for dim in (0, 1):
        # Both ROIs start at a multiple of 3; edge index is coordinate of new block.
        rgbdiff = np.any(np.diff(rgb, axis=dim) != 0, axis=2)
        d = np.moveaxis(np.abs(np.diff(Y, axis=dim)), dim, 0)
        b = np.arange(1, d.shape[0]+1)%3 == 0
        print(name, 'yx'[dim], 'off-grid changed RGB edges', np.moveaxis(rgbdiff, dim, 0)[~b].sum(),
              '/', d[~b].size, 'on-grid changed fraction, |dY| median/p95/max incl zeros',
              *(f'{v:.6f}' for v in [np.moveaxis(rgbdiff, dim, 0)[b].mean(), *np.quantile(d[b], [.5,.95,1])]))


def profile(Y, x0, x1):
    # Independent content texels; average an x strip, fit 4 samples on each side.
    y = np.arange(RIGHT[1]+1, RIGHT[3], 3)
    z = Y[1::3, x0-RIGHT[0]:x1-RIGHT[0]].mean(1)
    candidates = []
    for i in range(4,len(y)-4):
        l = np.polyfit([-12,-9,-6,-3], z[i-4:i], 1)
        r = np.polyfit([3,6,9,12], z[i+1:i+5], 1)
        candidates.append((abs(r[0]-l[0]), y[i], l[0], r[0], r[1]-l[1],
                           (z[i-3]+z[i+3])/2-z[i]))
    # NMS radius 18px (<1 cell); no 41px comb imposed. Drop low-contrast tails.
    picks=[]
    for c in sorted(candidates, reverse=True):
        if 272 <= c[1] <= 500 and c[0] > .000045 and all(abs(c[1]-v[1])>18 for v in picks):
            picks.append(c)
    return sorted(picks,key=lambda c:c[1])


def annotations(rgb, gap, knots):
    out=Image.new('RGB',(638,423),'#19212b')
    out.paste(Image.fromarray(rgb),(8,34))
    # Zoom (~4x) of unmodified values, with grid visible rather than interpolated.
    part=Image.fromarray(rgb).crop((6,99,78,156)).resize((288,228),Image.Resampling.NEAREST)
    out.paste(part,(336,67))
    out.paste(Image.fromarray(gap),(8,367))
    d=ImageDraw.Draw(out)
    d.text((8,8),'Right of panel: x966:1272, y240:522',fill='white')
    d.text((336,8),'4x inset: x972:1044, y339:396',fill='white')
    d.text((336,28),'Grid bars: 3 px (pink), 41 px (cyan)',fill='white')
    d.line((336,52,348,52),fill='pink',width=3)
    d.line((368,52,532,52),fill='cyan',width=3)
    d.rectangle((14,133,85,189),outline='white')
    for c in knots:
        y=34+c[1]-RIGHT[1]
        d.line((8,y,57,y),fill='cyan')
        d.text((59,y-7),str(c[1]),fill='white',stroke_width=1,stroke_fill='black')
    d.text((8,322),'Cyan ticks: curvature peaks in x969:1017; labels = screenshot y.',fill='cyan')
    d.text((8,345),'Between pillars below panel: x270:744, y684:720 (original size)',fill='white')
    out.save(D/'shadow-annotated.png')


def run(source):
    rgb,gap = image_data(source)
    print('ROI sha256 decoded RGB right / gap',*(hashlib.sha256(a.tobytes()).hexdigest() for a in (rgb,gap)))
    print('px/cell, px/probe', CELL, 2*CELL)
    block_stats(rgb,'right')
    block_stats(gap,'gap')
    Y = luminance(rgb)
    strip = [(969,1017),(1017,1065),(1065,1113)]
    print('x span; knot y, spacing px, slopes L/R per cell, extrapolated jump, signed 9px chord-midpoint Y')
    for x0,x1 in strip:
        prev=None
        k=profile(Y,x0,x1)
        for _,y,l,r,jump,chord in k:
            print(x0,x1,y,y-prev if prev else '-',*(f'{v:.6f}' for v in (l*CELL,r*CELL,jump,chord)))
            prev=y
        a=np.array([c[1] for c in k])
        print('period linear fit px', np.polyfit(np.arange(len(a)),a,1)[0], 'spacings', np.diff(a))
    print('interior |3px vertical change| vs nearest samples straddling a detected knot (x969:1017)')
    y=np.arange(241,522,3)
    z=Y[1::3,3:51].mean(1)
    k=np.array([c[1] for c in profile(Y,*strip[0])])
    edge=359.5+29.845/.333333*CELL
    for label,o in [('centre',edge-CELL),('containing edge',edge)]:
        expected=o+np.rint((k-o)/(2*CELL))*2*CELL
        print('unshifted '+label+' residuals px',np.round(k-expected,2))
    mid=(y[1:]+y[:-1])/2
    dist=np.min(abs(mid[:,None]-k),axis=1)
    use=(mid>=k.min()-3)&(mid<=k.max()+3)
    for mask in (dist<=2,dist>=8):
        v=abs(np.diff(z))[use&mask]
        print(len(v),'median/max',np.median(v),v.max())
    print('contour Y=.09: x, interpolated y (mean over ~1/2 cell x)')
    points=[]
    for x in [990,1032,1074,1116,1158,1200,1242]:
        z=Y[1::3,x-966-4:x-966+5].mean(1)
        i=np.flatnonzero(z<.09)[0]
        cy=y[i-1]+3*(.09-z[i-1])/(z[i]-z[i-1])
        points.append((x,cy))
        print(x,f'{cy:.2f}')
    print('isophote angle deg (down from right)',np.rad2deg(np.arctan(np.polyfit(*np.array(points).T,1)[0])))
    print('gap luminance range', np.quantile(luminance(gap),[.05,.95]))
    # In the gap we can scan horizontally for >10 probe pitches; avoid pillar edges.
    gx=np.arange(271,744,3)
    g=luminance(gap)[:,1::3].mean(0)
    peaks=[]; chords=[]
    for i in np.flatnonzero((gx>=297)&(gx<=705)):
        l=np.polyfit([-12,-9,-6,-3],g[i-4:i],1)
        r=np.polyfit([3,6,9,12],g[i+1:i+5],1)
        peaks.append((abs(r[0]-l[0]),gx[i]))
        chords.append(abs((g[i-3]+g[i+3])/2-g[i]))
    picked=[]
    for v,px in sorted(peaks,reverse=True):
        if v>.000045 and all(abs(px-other)>18 for other in picked): picked.append(int(px))
    print('gap horizontal profile x297:705, peaks same threshold, p95 |9px chord|',sorted(picked),np.quantile(chords,.95))
    annotations(rgb,gap,profile(Y,*strip[0]))


if __name__=='__main__':
    p=argparse.ArgumentParser()
    p.add_argument('--source', help='original capture; regenerate lossless ROI atlas')
    run(p.parse_args().source)
