"""Linear RGB radiance. Analytic incident field replaces transport, not the CH fit."""
import numpy as np

pi = np.pi
tau = 2*pi
Y0, Ym = 1/np.sqrt(tau), 1/np.sqrt(pi)
gold = 0.6180339887
m = np.repeat(np.arange(1, 5), 2)


def jitter(t):
    i = t % 16
    return np.array([(i*gold) % 1, int(f'{i:04b}'[::-1], 2)/16]) - .5


def terms(t):
    a = np.asarray(t)[..., None] * np.arange(1, 5)
    return np.stack([np.cos(a), np.sin(a)], -1).reshape(a.shape[:-1]+(8,))


def basis(t):
    return np.concatenate([np.full(np.shape(t)+(1,), Y0), Ym*terms(t)], -1)


def light(t, phase):
    t = np.asarray(t)[..., None] - phase
    return (.27 + np.array([.14, .07, .02])*np.cos(2*t+.6)
            + np.array([1.6, .73, .19])*np.exp(12*(np.cos(t)-1)))


def fit(t, L, w, window=True):
    mean = np.average(L, axis=0, weights=w)
    ac = Ym * (terms(t).T @ ((L-mean) * w[:, None]))
    if window:
        ac *= np.sinc(m[:, None]/5)
    return np.vstack([mean/Y0, ac])


def integrals(phase):
    t = (-.5+np.arange(8))*tau/8
    width = tau/8
    sub = ((np.arange(2048)+.5)/2048-.5)*width
    return width*light(t[:, None]+sub, phase).mean(1)


def project8(integral):
    t = (-.5+np.arange(8))*tau/8
    width = tau/8
    # Four identical native cells. Bridge converts sum of integrals by 1/pi.
    L = 4*integral/pi
    out = fit(t, L, np.full(8, width), False)
    out[1:] *= np.sinc(m[:, None]/8)
    out[-2:] = 0
    return out


def rgb9(c):
    for e in range(32):
        step = 2.**(e-24)
        if np.max(c)/step < 511.5:
            return step*np.floor(c/step+.5)
    raise ValueError('range')


def signed(c, mixed=False):
    out = c.astype('float32')
    out[0] = rgb9(out[0])
    maximum = np.max(np.abs(out[1:]))
    if maximum:
        for group, Q in [(slice(1, 3), 32767 if mixed else 127), (slice(3, 9), 127)]:
            step = np.float32(maximum/Q)
            out[group] = np.clip(np.rint(out[group]/step), -Q, Q)*step
    return out


def radiance9(c):
    exponent = np.clip(np.ceil(np.log2(max(np.max(np.abs(c)), 1e-6)))+15, 0, 31)
    step = 2.**(exponent-24)
    return np.clip(np.floor(c/step+.5), 0, 511)*step


def hash2(x, y):
    mask = 2**32-1
    x, y = ((v*1664525+1013904223) & mask for v in (x, y))
    for _ in range(2):
        x = (x+y*1664525) & mask
        y = (y+x*1664525) & mask
        x ^= x >> 16
        y ^= y >> 16
    return x


def fresh(p, t):
    x, y = map(int, p)
    k = hash2(x//2, y//2) % 4
    return ((t+8-(t//4)%4-k) % 4) == (x%2+2*(y%2))


def gather(t, phase, shifted, correct=True, finite=False):
    nominal = np.array([21., 21.])
    c = nominal + (jitter(t)-.5 if shifted else 0.)
    pcoord = c/4-.5
    base = np.floor(pcoord).astype(int)
    fx, fy = pcoord-base
    phi = np.arange(16)
    dirs = (phi+(t*gold)%1)*tau/16
    u = np.stack([np.cos(dirs), np.sin(dirs)], -1)
    all_d, all_l, all_w = [], [], []
    for i, w in enumerate([(1-fx)*(1-fy), fx*(1-fy), (1-fx)*fy, fx*fy]):
        p = base+[i%2, i//2]
        pc = (p+.5)*4
        # Assume a warm cascade; last actual update (can exceed age three).
        age = next(a for a in range(8) if fresh(p, t-a))
        old = (phi+((t-age)*gold)%1)*tau/16
        def exitpoint(origin, unit, center):
            dist = np.divide(center + np.where(unit >= 0, 4., -4.) - origin, unit,
                             out=np.full_like(unit, np.inf), where=np.abs(unit)>1e-14)
            return origin + unit*np.min(dist, axis=1)[:, None]
        hit = exitpoint(pc, u, c)-c
        d = np.arctan2(hit[:, 1], hit[:, 0]) if correct else dirs
        # Second fixture: light painted on the wall of the nominal child's box.
        if finite:
            old_u = np.stack([np.cos(old), np.sin(old)], -1)
            v = exitpoint(pc, old_u, nominal)-nominal
            old = np.arctan2(v[:, 1], v[:, 0])
        L = light(old, phase).astype('float16').astype(float)
        all_d.extend(d)
        all_l.extend(L)
        all_w.extend([w*tau/16]*16)
    return fit(np.array(all_d), np.array(all_l), np.maximum(all_w, 1e-4))


def run():
    angles = (np.arange(1024)+.5)*tau/1024
    B = basis(angles)
    print('RGB angular RMSE in linear radiance; bias=noiseless time-mean vs truth; flicker=RMS about time-mean')
    print('method             bias   flicker   model*    pack*   total   irrRMSE    o1pack     packedSD')
    data = {}
    for phase in (np.arange(8)+.31)*tau/8:
        truth = light(angles, phase)
        ref = fit(angles, truth, np.full(1024, tau/1024), False)
        # Exact sampled truth, diffuse gain 1/(1+m²) on *all* FFT modes.
        gain = 1/(1+np.arange(len(angles)//2+1)**2)
        irr = pi*np.fft.irfft(np.fft.rfft(truth, axis=0)*gain[:, None], axis=0)
        C8 = project8(integrals(phase))
        cases = {}
        for t in range(128):
            d = (np.arange(16)+(t*gold)%1)*tau/16
            direct = fit(d, light(d, phase), np.full(16, tau/16))
            active = gather(t, phase, False)
            hybrid = gather(t, phase, True)
            wall = gather(t, phase, False, finite=True)
            plainwall = gather(t, phase, False, correct=False, finite=True)
            choices = [('ideal3', ref*np.array([1]*7+[0]*2)[:, None], None, 0),
                       ('ideal4', ref, None, 0),
                       ('8/int8', C8, signed, 0), ('8/mixed', C8, lambda c: signed(c, True), 0),
                       ('16/direct-rect', fit(d, light(d, phase), np.full(16, tau/16), False), None, 0),
                       ('16/direct', direct, None, 0), ('16/active-f32', active, None, .75),
                       ('16/active-R9', active, radiance9, .75),
                       ('16/hybrid-raw', hybrid, None, 0), ('16/hybrid-f32', hybrid, None, .75),
                       ('16/hybrid-clip', hybrid, lambda c: np.maximum(0, c), .75),
                       ('16/hybrid-R9', hybrid, radiance9, .75),
                       ('wall/plain', plainwall, None, .75), ('wall/correct', wall, None, .75)]
            for name, new, codec, a in choices:
                old, prev, hist = cases.get(name, (np.zeros_like(new), np.zeros_like(new), []))
                f = (1-a)*new+a*old
                p = (1-a)*new+a*prev
                if a and t == 0:
                    f *= 0
                    p *= 0
                if codec:
                    p = codec(p)
                if t >= 64:
                    hist.append((f, p))
                cases[name] = (f, p, hist)
        for name, (_, _, hist) in cases.items():
            f, p = np.moveaxis(np.array(hist), 1, 0)
            z, y = B @ f, B @ p
            o1 = B[:, 1:3] @ (p-f)[:, 1:3]
            i = pi*(B @ (p / np.r_[1, 1+m*m][None, :, None]))
            mse = lambda x: np.mean(x*x)
            row = [mse(z.mean(0)-truth), mse(z-z.mean(0)), mse(z-truth),
                   mse(y-z), mse(y-truth), mse(i-irr), mse(o1), mse(y-y.mean(0))]
            data.setdefault(name, []).append(row)
    for name, rows in data.items():
        print(f'{name:16}', ' '.join(f'{v:9.7f}' for v in np.sqrt(np.mean(rows, axis=0))))
    print('order     sector8 gain    window16 gain')
    for order in range(1, 5):
        print(order, f'{(np.sinc(order/8)**2 if order<4 else 0):18.5f} {np.sinc(order/5):16.5f}')
    print('8-sector lamp toggle: worst over 4 starting quadrants and 8 lobe angles and on/off')
    print('pole   residual after 1, 4, 8, 16 accepted attempts (fraction initial angular RMS); t90')
    for a in (0., .5, .75, .9375):
        errors = []
        for q0 in range(4):
            for phase in (np.arange(8)+.31)*tau/8:
                lit = integrals(phase)
                for start, end in [(lit, 0*lit), (0*lit, lit)]:
                    cache = start.copy()
                    s, target = signed(project8(start)), signed(project8(end))
                    initial = np.linalg.norm(s-target)
                    row = []
                    for t in range(64):
                        q = (t+q0)%4
                        cache[2*q:2*q+2] = end[2*q:2*q+2]
                        s = signed((1-a)*project8(cache)+a*s)
                        # Orthonormal CH: coefficient L2 ratio == angular RMS ratio.
                        row.append(np.linalg.norm(s-target)/initial)
                    errors.append(row)
        worst = np.max(errors, axis=0)
        print(f'{a:6.4f}', *(f'{v:.5f}' for v in worst[[0, 3, 7, 15]]),
              next(t+1 for t in range(len(worst)) if max(worst[t:])<=.1))


if __name__ == '__main__':
    run()
