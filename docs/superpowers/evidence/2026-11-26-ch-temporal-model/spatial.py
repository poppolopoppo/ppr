"""Periodic all-open patch. Native units, no boundary padding, deterministic phases."""
import numpy as np
from angular import jitter, radiance9

pi = np.pi
N, sub = 16, 8                          # 32 cells, reference at 1/4 cell
p = 1+2*np.arange(N)
X, Y = np.meshgrid(p, p)
axis = 1+2*np.arange(N*sub)/sub
x, y = np.meshgrid(axis, axis)
base = np.floor((axis-1)/2).astype(int)
u = (axis-1)/2-base


def scene(x, y):
    return (1.3 + .65*np.cos(2*pi*(3*x+y)/32+.22) + .35*np.sin(2*pi*(x-4*y)/32+.61)
            + .18*np.cos(2*pi*(5*x+2*y)/32-.72))


def probe(dx, dy, native):
    def sampled(x, y):
        if not native:
            return scene(x, y)
        b, c = np.floor(x-.5)+.5, np.floor(y-.5)+.5
        fx, fy = x-b, y-c
        return sum(scene(b+i, c+j)*(fx if i else 1-fx)*(fy if j else 1-fy)
                   for i in (0, 1) for j in (0, 1))
    return sum(sampled(X+dx+i, Y+dy+j) for i in (-.5, .5) for j in (-.5, .5))/4


def reconstruct(P, mode):
    b = base
    if mode == 'nearest':
        k = (b+(u >= .5)) % N
        return P[np.ix_(k, k)]
    if mode == 'cubic':
        W = [-.5*u*(1-u)**2, 1-2.5*u*u+1.5*u**3,
             .5*u+2*u*u-1.5*u**3, -.5*u*u*(1-u)]
        offsets = [-1, 0, 1, 2]
    else:
        W, offsets = [1-u, u], [0, 1]
    h = sum(P[:, (b+i) % N]*w for i, w in zip(offsets, W))
    out = sum(h[(b+i) % N]*w[:, None] for i, w in zip(offsets, W))
    if mode == 'cubic':
        central = [P[np.ix_((b+i)%N, (b+j)%N)] for i in (0, 1) for j in (0, 1)]
        return np.clip(out, np.min(central, axis=0), np.max(central, axis=0))
    return out


def run():
    truth = scene(x, y)
    js = np.array([jitter(t) for t in range(16)])
    jc = js-js.mean(0)
    print('16-phase mean (cells):', *(f'{v:.6f}' for v in js.mean(0)))
    print('sampling      gain  pole   reader    meanRMSE  p95|err|  sparkle   knot95   totalRMS')
    for src, amp, a, mode in [
        ('native', 0, 0, 'nearest'), ('native', 0, 0, 'linear'), ('native', 0, 0, 'cubic'),
        ('native', .5, .75, 'linear'), ('native', 1, 0, 'linear'),
        ('native', 1, .5, 'linear'), ('native', 1, .75, 'linear'),
        ('native', 1, .9375, 'linear'), ('native', 2, .75, 'linear'),
        ('oracle', 1, .75, 'linear'), ('literal', 1, .75, 'linear')]:
        shifts = (js-.5 if src == 'literal' else jc)*amp
        samples = [probe(*j, native=(src != 'oracle')) for j in shifts]
        state = samples[0]
        frames = []
        for t in range(272):
            state = a*state+(1-a)*samples[t%16]
            if t >= 256:
                frames.append(reconstruct(state, mode))
        frames = np.array(frames)
        avg = frames.mean(0)
        err = avg-truth
        # Excess slope change across probe lines, relative to true curvature.
        jumps = []
        for dim in (0, 1):
            second = (np.roll(err, 1, dim)-2*err+np.roll(err, -1, dim))/(2/sub)
            jumps.extend(np.take(second, np.arange(0, N*sub, sub), axis=dim).ravel())
        vals = [np.mean(err**2)**.5, np.quantile(abs(err), .95), np.mean((frames-avg)**2)**.5,
                np.quantile(np.abs(jumps), .95), np.mean((frames-truth)**2)**.5]
        print(f'{src:11} {amp:5.1f} {a:6.4f} {mode:8}', *(f'{v:9.5f}' for v in vals))
    print('frequency (cycles/native cell), axis fundamental gain (exact tent x box x phase average)')
    def response(f, amp, native):
        d = amp*jc[:, 0]
        ph = (np.exp(2j*pi*f*np.floor(d))*(1-(d%1)+(d%1)*np.exp(2j*pi*f))
              if native else np.exp(2j*pi*f*d))
        return np.sinc(2*f)**2*np.cos(pi*f)*abs(np.mean(ph))
    print('gain  f=.0625   .125     .1875    .25     .3125*   f50   period50')
    for amp in (0, .5, 1, 2):
        vs = [response(f, amp, True) for f in (.0625, .125, .1875, .25, .3125)]
        f50 = next(f for f in np.linspace(0, .25, 2501) if response(f, amp, True)<=.5)
        print(f'{amp:4.1f}', *(f'{v:8.4f}' for v in vs+[f50, 1/f50]))
    print('spatial decomposition: sampling (reconstructed box minus reconstructed point),')
    print('interpolation (from exact probe points vs truth), packing (RGB9E5 DC vs float), combined')
    for mode in ('linear', 'cubic'):
        pts = reconstruct(scene(X, Y), mode)
        P = probe(0, 0, True)
        box = reconstruct(P, mode)
        # Gray DC triplet: first legal exponent, same component in each channel.
        dc = P*np.sqrt(2*pi)
        step = 2.**(np.maximum(0, np.floor(np.log2(dc/511.5))+25)-24)
        gray = reconstruct(step*np.floor(dc/step+.5)/np.sqrt(2*pi), mode)
        print(mode, *(f'{np.sqrt(np.mean(v*v)):.6f}'
                      for v in (box-pts, pts-truth, gray-box, gray-truth)))
    # Single open column x=0 between opaque walls. All 2-cell blocks contain a
    # sink: fineTapWeight rejects every tap for every open receiver. Give the
    # fallback ideal probe-centre values to isolate *reader* discontinuities.
    along = lambda y: 1+.65*np.sin(2*pi*3*y/32+.2)
    val = along(1+2*np.floor(axis/2))
    print('1-cell open strip: fraction forced nearest; p95 error; max adjacent step (same with gated cubic)')
    print(1., f'{np.quantile(np.abs(val-along(axis)),.95):.5f}',
          f'{np.max(abs(np.roll(val, 1)-val)):.5f}')
    print('alias example, f=5/16 native: amplitude at folded 3/16; at true 5/16')
    for amp in (0, 1, 2):
        h = response(5/16, amp, True)
        folded = h*np.sinc(2*3/16)**2/np.sinc(2*5/16)**2
        print(amp, f'{folded:.5f} {h:.5f}')
    print('quadrant phase subsets: q, phases, centered dx/dy mean')
    for q in range(4):
        print(q, list(range(q, 16, 4)), *(f'{v:+.4f}' for v in jc[q::4].mean(0)))
    print('step: pole  Neff  lagUpdates single90 fourRamp90 worst90 packOn90 packOff90 packOnEnd')
    for a in (0., .5, .75, .9375):
        n = np.arange(1, 257)
        # Equal contribution from all quadrants; separate last-quadrant-only case.
        def filt(seq, start, pack=False):
            s = start
            out = []
            for v in seq:
                s = (1-a)*v+a*s
                if pack:
                    s = radiance9(s)
                out.append(s)
            return np.array(out)
        single = 1-a**n
        ramp = filt(np.minimum(n/4, 1), 0)
        worst = filt(n>=4, 0)
        on = filt(np.ones(len(n))*2.506628, 0, True)/2.506628
        off = filt(np.zeros(len(n)), 2.506628, True)/2.506628
        t90 = lambda seq: np.flatnonzero(seq >= .9)[0]+1
        print(f'{a:7.4f} {(1+a)/(1-a):6.1f} {a/(1-a):10.2f}', t90(single), t90(ramp),
              t90(worst), t90(on), t90(1-off), f'{on[-1]:.5f}')
    # IID temporal noise benchmark: fixed seed, unit spatially local variance.
    noise = np.random.default_rng(20261126).normal(size=131072)
    print('pole  independent noise SD / input SD   gain @ 1/16    @ 1/4   @ 1/2 cycles/update')
    for a in (0., .5, .75, .9375):
        s = 0.
        ys = []
        for v in noise:
            s = a*s+(1-a)*v
            ys.append(s)
        gains = [(1-a)/abs(1-a*np.exp(-2j*pi*f)) for f in (1/16, .25, .5)]
        print(f'{a:6.4f}', *(f'{v:16.5f}' for v in [np.std(ys[256:])/noise.std()]+gains))


if __name__ == '__main__':
    run()
