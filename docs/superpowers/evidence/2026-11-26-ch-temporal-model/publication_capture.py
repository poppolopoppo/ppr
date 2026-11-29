"""Score registered scene pixels, not the UI or HDR radiance. Run from any cwd."""
import hashlib
from pathlib import Path
import subprocess

import numpy as np

ROOT = Path(__file__).resolve().parents[4]
CAP = ROOT / "out/build/clang-rel/game/captures"
OUTER = np.array([(876,568),(884,548),(904,540),(924,548),(932,568),
                  (924,588),(904,596),(884,588)]) + .5
LAMPS = np.array([(897.5,568.5),(904.5,568.5),(911.5,568.5)])
Y = np.array([.2126,.7152,.0722])


def load(path):
    try:
        from PIL import Image
        return np.asarray(Image.open(path).convert("RGB"))
    except ImportError:
        raw = subprocess.check_output(["magick", str(path), "-depth", "8", "rgb:-"])
        return np.frombuffer(raw, np.uint8).reshape(720,1280,3)


def blocked(points, lamp):
    """Exact segment-square intersection, ignoring glass and indirect light."""
    direction = points-lamp
    inv = 1 / np.where(abs(direction)<1e-10, 1e-10, direction)
    result = np.zeros(len(points), bool)
    for centre in OUTER:
        a, b = (centre-4.5-lamp)*inv, (centre+4.5-lamp)*inv
        lo = np.maximum(0, np.minimum(a,b).max(axis=1))
        hi = np.minimum(1, np.maximum(a,b).min(axis=1))
        result |= lo <= hi
    return result


def measure(time, camera, zoom):
    path, = CAP.glob(f"*{time}*.png")
    print("\n",path.name,hashlib.sha256(path.read_bytes()).hexdigest())
    image = load(path)
    scale = 120/zoom
    rgb = image[::2,::2].astype(float)/255
    rgb = np.where(rgb<=.04045,rgb/12.92,((rgb+.055)/1.055)**2.4)
    lum = rgb@Y
    yy,xx = np.indices(lum.shape)*2+1
    x,y = xx/scale + 3*camera[0], (720-yy)/scale + 3*camera[1]
    near_line, off_line = [], []
    for cx,cy in OUTER:
        for pos,along,axis in ((x-cx+4.5,y-cy+4.5,1),(y-cy+4.5,x-cx+4.5,0)):
            good = (pos>1+4/scale)&(pos<7-4/scale)&(along>1)&(along<7)
            d2 = abs(np.roll(lum,-2,axis)+np.roll(lum,2,axis)-2*lum)/2
            dist = abs(pos%2-1)
            near_line.extend(d2[good & (dist<1.1/scale)])
            off_line.extend(d2[good & (dist>1-1.1/scale)])
    print("world pitch px; h=4 px |D2|/2 Y, probe/mid, n",2*scale,
          *[np.percentile(v,95) for v in (near_line,off_line)],len(near_line))
    # Three rings outside the seals. Use four-fold angular-block holdout.
    # Keep true cell/room extents, frame edges and the two menus out of the sample.
    centre = LAMPS[1]
    angle = np.arange(720)*np.pi/360
    dr = np.stack([np.cos(angle),np.sin(angle)],axis=1)
    for radius in (38,42,46):
        points = centre+radius*dr
        px = (points[:,0]-3*camera[0])*scale
        py = 720-(points[:,1]-3*camera[1])*scale
        good = (px>80)&(px<1248)&(py>40)&(py<697)&~((px>930)&(py<380))
        if time=="200942":
            good &= ~((px>635)&(py<110))
        # Linear sampling between centres of 2x2 resolved blocks.
        u,v = (px[good]-1)/2,(py[good]-1)/2
        ix,iy = u.astype(int),v.astype(int)
        u,v = u-ix,v-iy
        colors = sum(rgb[iy+j,ix+i]*((u if i else 1-u)*(v if j else 1-v))[:,None]
                     for i in (0,1) for j in (0,1))
        obs = colors@Y
        th=angle[good]
        base=np.stack([np.ones(len(th))]+[fn(k*th) for k in (1,2,3)
                      for fn in (np.sin,np.cos)],axis=1)
        visibility = []
        for lamp,width in zip(LAMPS,(3,5,3)):
            vis = [~blocked(points[good],lamp+[dx,dy])
                   for dx in np.arange(width)-width//2 for dy in np.arange(width)-width//2]
            visibility.append(np.mean(vis,axis=0))
        eighth=np.stack([np.sin(8*th),np.cos(8*th)],axis=1)
        masks=np.array(visibility).T
        fold=(np.floor(np.rad2deg(th)/5+1e-8).astype(int)%4)
        errors=[]
        for design in (base,np.column_stack((base,eighth)),np.column_stack((base,masks)),
                       np.column_stack((base,masks,eighth))):
            residual=np.empty_like(obs)
            for k in range(4):
                keep=fold!=k
                residual[~keep]=obs[~keep]-design[~keep]@np.linalg.lstsq(design[keep],obs[keep],rcond=None)[0]
            errors.append(np.sqrt(np.mean(residual**2)))
        # Eighth-harmonic peak amplitude after removing the smooth envelope jointly.
        fit=np.linalg.lstsq(np.column_stack((base,eighth)),obs,rcond=None)[0]
        print(f"r={radius}, n={len(th)}; A8, P95-P05; CV RMS smooth/+8/+geometry/+both:",
              *[f"{n:.6f}" for n in (np.linalg.norm(fit[-2:]),np.ptp(np.percentile(obs,[5,95])),*errors)])
        if radius==42:
            # Sensitivity ONLY, quantizing the decoded display colours as if
            # they were the DC; not an inverse of scene exposure / tonemapping.
            from angular import rgb9
            for key, rounded in (("RGB9E5",np.array([rgb9(c) for c in colors])),
                                 ("FP16",colors.astype(np.float16).astype(float))):
                err=(rounded-colors)@Y
                delta=np.linalg.lstsq(np.column_stack((base,eighth)),err,rcond=None)[0]
                print(key,"SDR re-encoding p95 |error|, perturbation harmonic amplitude",
                      f"{np.percentile(abs(err),95):.7f}", f"{np.linalg.norm(delta[-2:]):.7f}")


if __name__=="__main__":
    measure("020831",(273.113,170.238),19.619)
    measure("200942",(283.363,178.386),11.756)
