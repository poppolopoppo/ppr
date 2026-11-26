"""Work ledger at 804c8ba1. No timings inferred from counting dispatches."""
from fractions import Fraction
from math import floor, ceil, sqrt, pi


def work(edge, planes, top=None):
    if top is None:
        top = edge.bit_length() - 2
    sites = [((edge // 2) >> level) * edge for level in range(top + 1)]
    intervals = [n * ((2 << level) + 1) * planes for level, n in enumerate(sites)]
    radiances = [n * (2 << level) * planes for level, n in enumerate(sites)]
    return dict(source=1024**2, trace=sum(intervals[:2]), up=sum(intervals[2:]),
                sky=radiances[-1], down=sum(radiances[:-1]), draw=edge**2 * planes,
                bridge=(edge//2)**2)


def visits(level, direction, scale):
    # Interior/no extinction; count distinct boundary crossings of hrcPoint
    # endpoints analytically, without the 16-visit cap or FP roundoff.
    delta = (scale*(2 << level), scale*2*(direction-(1 << level)))
    origin = (scale*Fraction(501,1000), scale*Fraction(499,1000))
    times = set()
    for x, dx in zip(origin, delta):
        for face in range(floor(min(x,x+dx))+1, ceil(max(x,x+dx))):
            times.add((face-x)/dx)
    return 1 + len(times)


if __name__ == "__main__":
    warm, cold, coarse = work(1024,1), work(1024,4), work(512,4)
    assert warm["trace"] == 1572864 + 1310720
    print("stage | warm/cold/coarse | coarse/warm, coarse/cold")
    for row in [*warm, "directional", "total", "clean exposure included", "dirty exposure included"]:
        numbers = []
        for w in (warm, cold, coarse):
            if row == "directional":
                n = sum(w[k] for k in ("trace","up","sky","down","draw"))
            elif row == "total":
                n = sum(w.values())
            elif "exposure included" in row:
                n = sum(w.values()) + 1 + 1024**2 * (12 if row.startswith("dirty") else 1)
            else:
                n = w[row]
            numbers.append(n)
        a,b,c = numbers
        print(f"{row}: {a:,} / {b:,} / {c:,}; {c/a:.5f}, {c/b:.5f}")

    counts = []
    for scale in (1,2):
        visits_per_level = [[visits(l,d,scale) for d in range((2<<l)+1)] for l in (0,1)]
        counts.append(sum(sum(v) * ((512>>l)*1024) for l,v in enumerate(visits_per_level)))
        print("physical scale, visits by trace slope",scale,visits_per_level)
    print("native trace visit ratio, ideal clear interior",counts[1]/counts[0])

    # Median-delta what-ifs. Not three measurements or distribution bounds.
    coarse_equal = 9.03921 - .16875 - .47183 - .33641 + .36/4 - .26454 - .16411
    near = 2*.42768
    draw = 1.41326
    for label,tr,dr,extra in [("optimistic",1,1,0), ("central",1.5,1.25,.09723),
                              ("pessimistic",2,2,.09723+.27)]:
        print(label,"submitted ms",round(coarse_equal + (tr-1)*near + (dr-1)*draw + extra,4))

    # A representable, unmasked pure DC coefficient strip, period four cells.
    c0 = [0.,2.]
    interpolated = []
    for x in (.5,1.5,2.5,3.5):
        q = (x-1)/2
        i = floor(q)
        f = q-i
        interpolated.append((1-f)*c0[i%2]+f*c0[(i+1)%2])
    print("priorDC samples, fine vs coarse (before Y0)",interpolated,[1.]*4)
    print("RMS error after Y0",sqrt(sum((v-1)**2 for v in interpolated)/4)/sqrt(2*pi))
