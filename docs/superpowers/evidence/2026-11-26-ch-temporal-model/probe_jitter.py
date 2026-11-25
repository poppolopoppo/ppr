"""Frozen P1 opaque-core experiment. NumPy/Pillow; see buried.py for registration."""
import argparse
from pathlib import Path

import numpy as np
from PIL import Image, ImageDraw

import buried as b
from p1_readers import read

PHASES = np.array([[-1, -1], [1, -1], [-1, 1], [1, 1]]) * .25


def axis_matrix(offset, inside):
    """Native cell weights for each of the four dense probes along an axis."""
    out = np.zeros((4, 9))
    for k in range(4):
        if inside:
            out[k, 2*k:2*k+2] = [.5-offset, .5+offset]
        else:
            for cell in (2*k, 2*k+1):
                p = np.clip(cell+offset, 0, 8)  # extend the seal rim, never borrow air
                t = p % 1
                out[k, int(p)] += .5*(1-t)
                out[k, min(8, int(p)+1)] += .5*t
    return out


def sample(native, inside):
    return np.stack([np.einsum('ai,ijc,bj->abc', axis_matrix(dy, inside), native,
                               axis_matrix(dx, inside)) / b.Y0 for dx, dy in PHASES])


def states(samples, pole):
    # Same ordering as a fused bridge: instantaneous unpacked DC estimate,
    # blend with decoded accepted DC, then RGB9E5 -> Format C half RGB.
    s = b.hdrq(samples[0])
    for _ in range(512):
        start = s
        orbit = []
        for v in samples:
            s = b.hdrq(pole*s+(1-pole)*v)
            orbit.append(s)
        if np.array_equal(start, s):
            return np.stack(orbit)
    raise RuntimeError("packed history did not reach a four-phase orbit")


def verify_kernel(native):
    # Both the analytical phase response and cycle-averaged outer product
    # should agree with an independently shifted impulse stencil off the rim.
    for inside in (False,True):
        ops = [np.outer(axis_matrix(y,inside)[2],axis_matrix(x,inside)[2]) for x,y in PHASES]
        h = np.zeros(9)
        if inside:
            h[4:6] = .5
        else:
            h[3:7] = np.array([1,7,7,1])/16
        np.testing.assert_allclose(np.mean(ops,0),np.outer(h,h))
        v = sample(native,inside)
        a = .75
        s = v[0]
        for t in range(200):
            k = t%4
            s = a*s+(1-a)*v[k]
        analytic = sum(a**j*v[(k-j)%4] for j in range(4))*(1-a)/(1-a**4)
        np.testing.assert_allclose(s,analytic)


def lamp(v, pole):
    # Controlled uniform scaling of a real field, not an engine lamp capture.
    goal = states(v, pole)
    for mode in ("fresh", "ramp", "last"):
        times = []
        residual = []
        for off in (False, True):
            for start in range(4):
                s = goal[start-1] if off else np.zeros_like(v[0])
                errors = []
                for n in range(1, 193):
                    k = (start+n-1) % 4
                    frac = {"fresh": 1, "ramp": min(1, n/4), "last": float(n >= 4)}[mode]
                    val = v[k]*(1-frac if off else frac)
                    s = b.hdrq(pole*s+(1-pole)*val)
                    err = (s if off else s-goal[k]) @ b.lum
                    errors.append(np.linalg.norm(err)/np.linalg.norm(goal[k] @ b.lum))
                times.append(1+max((j+1 for j,e in enumerate(errors) if e > .1), default=0))
                residual.append(errors[3])
        print(f'NW packed toggle pole={pole} {mode}: worst t90={max(times)}, residual@4={max(residual):.5f}')


def encode(rgb):
    a = np.clip(rgb, 0, 1)
    return Image.fromarray(np.uint8(np.rint(255*np.where(a <= .0031308, 12.92*a, 1.055*a**(1/2.4)-.055))))


def main(root, dest):
    old, _, G = b.parse(root/'hrc-opaque-native/nw-seal-native-and-ch.txt')
    base = b.pixels(root/'hrc-sector-filter/after-far/frozen.png')
    after = b.pixels(root/'hrc-native-fill/after-far/frozen.png')
    assert np.array_equal(b.hdrq(b.box(old)/b.Y0), G[:4,:4])
    verify_kernel(old)
    print('NW native median switch/same, named seam:', *b.steps(old)[:3])
    print('frequency cycles/cell; original, displaced, displaced diagonal, displaced axis with tent')
    for f in (0, .0625, .125, .1875, .25, .375, .5):
        h = np.cos(np.pi*f)
        s = h*(.75+.25*np.cos(2*np.pi*f))
        print(f'{f:.4f} {h:.5f} {s:.5f} {s*s:.5f} {s*np.sinc(2*f)**2:.5f}')
    for a in (0, .25, .75, .9375, .98):
        lamp(sample(old, False), a)

    roi, x, y = b.roi(base, b.poses[-1])
    mask = (x>1)&(x<7)&((y>1)&(y<7))[:,None]
    gain = np.median((b.inverse(roi)/np.maximum(b.proj(G[:4,:4]*b.Y0,x,y,b.dense),1e-6))[mask],axis=0)
    scores = {}
    panels = []
    for name, pose in zip(b.names, b.poses):
        f, x, y = b.roi(base, pose)
        sc = b.inverse(f)
        K = b.knots(sc,x,y)
        mask = (x>1)&(x<7)&((y>1)&(y<7))[:,None]
        xi = [np.argmin(abs(x-t)) for t in np.arange(.5,9)]
        yi = [np.argmin(abs(y-t)) for t in np.arange(.5,9)]
        prior = sc[np.ix_(yi,xi)]/gain
        k12 = b.knots(b.inverse(b.roi(after,pose)[0]),x,y)[1:5,1:5]/gain
        rim = old if name == 'NW' else b.boundaries(K[1:5,1:5]/gain,k12,prior)
        native = b.hdrq(b.nearest(rim))
        orig = b.publish(native)
        single = lambda p: p[None,...]
        wx, wy = np.meshgrid((x+1)/2,(y+1)/2)
        cubic = np.stack([read(K[:,:,c],wx,wy,'cubic') for c in range(3)],axis=-1)
        ds = cubic - b.proj(K,x,y,b.L)
        def image(delta):
            return (f+b.forward(sc+delta)-b.forward(sc)).clip(0,1)

        ims = {'baseline':single(f), 'bounded cubic':single(image(ds))}
        def render(dc):
            return np.stack([image(b.proj(p-orig,x,y,b.dense)*gain) for p in dc])
        medial = b.models(rim)['medial1-2']
        ims['medial 1-2'] = render(single(b.publish(medial)))
        for inside in (True,False):
            tag = 'weights' if inside else 'offset'
            v = sample(native, inside)
            if inside:
                np.testing.assert_allclose(v.mean(0)*b.Y0, b.box(native))
            for a in (.25, .75, .9375, .98):
                ims[f'{tag} {a}'] = render(states(v,a)*b.Y0)
            ims[f'{tag} folded'] = render(single(b.hdrq(v.mean(0))*b.Y0))
        c0 = b.metrics(f@b.lum,x,y)[1]
        for key, frames in ims.items():
            ys = frames@b.lum
            avg = ys.mean(0)
            score, cont = b.metrics(avg,x,y)
            phases = [b.metrics(Y,x,y) for Y in ys]
            se = np.mean(((ys-avg)[:,mask])**2,axis=0)
            scores.setdefault(key,[]).append((score,100*cont/c0,se,
                np.array([100*m[1]/c0 for m in phases]),[m[0][0] for m in phases]))
            if name == 'NW':
                # This pair is after presentation, not the native discontinuity gate.
                col = np.argmin(abs(x-3.5))
                dy = np.interp([3.5,4.5],y[::-1],avg[::-1,col])
                print(f'NW {key:16} displayed named pair |ΔY| {abs(np.diff(dy)[0]):.6f}, sparkle {np.sqrt(se.mean()):.6f}')
        panels.append({k:[encode(np.where(mask[...,None],z,f)) for z in frames] for k,frames in ims.items()
                       if k in ('baseline','bounded cubic','medial 1-2','offset 0.75','offset folded')})

    print('model | phase-mean probe/all/native p95 | worst-phase pooled probe p95 | sparkle RMS/p95 pixel SD | phase-mean contrasts W SW S SE E NE N NW | extremes any phase/face')
    for key, rows in scores.items():
        sc,ct,se,phase,per = zip(*rows)
        p95s = [b.q95(np.concatenate(a)) for a in zip(*sc)]
        worst = max(b.q95(np.concatenate(a)) for a in zip(*per))
        ss = np.concatenate(se)
        print(f'{key:16}', ' '.join(f'{z:.6f}' for z in (*p95s,worst,np.sqrt(ss.mean()),np.sqrt(np.quantile(ss,.95)))),
              ' '.join(f'{z:.2f}' for z in ct), f'[{np.min(phase):.2f},{np.max(phase):.2f}]')

    order = ['baseline','offset 0.75','offset folded','bounded cubic','medial 1-2']
    # Does the simulated modulation survive final 8-bit presentation?
    for i,face in enumerate(panels):
        frames = np.stack([np.asarray(im) for im in face['offset 0.75']])
        _,x,y = b.roi(base,b.poses[i])
        mask = (x>1)&(x<7)&((y>1)&(y<7))[:,None]
        delta = np.ptp(frames,axis=0).max(-1)[mask]
        print(f'{b.names[i]} offset .75, fraction core changing >=1 sRGB code: {np.mean(delta>=1):.3f}; '
              f'p95 cycle range in max RGB channel: {np.quantile(delta,.95):.1f} codes')
    images = []
    for p in range(4):
        panel = Image.new('RGB',(8*98,len(order)*116))
        draw = ImageDraw.Draw(panel)
        for j,k in enumerate(order):
            for i,face in enumerate(panels):
                frames = face[k]
                panel.paste(frames[p%len(frames)],(98*i,116*j+18))
                draw.text((98*i+1,116*j+2),f'{b.names[i]} {["P1","EMA "+str(p),"folded","cubic","medial"][j]}',fill='white')
        images.append(panel)
    images[0].save(dest/'probe-jitter.png',save_all=True,append_images=images[1:],duration=200,loop=0)


if __name__=='__main__':
    p=argparse.ArgumentParser()
    p.add_argument('--diag',type=Path,default=b.D.parents[3]/'out/diagnostics')
    p.add_argument('--output',type=Path,default=b.D)
    args=p.parse_args()
    main(args.diag,args.output)
