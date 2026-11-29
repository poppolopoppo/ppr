"""Logical traffic and loop-trip counts, assuming 1024² native, all-open."""
n = 1024**2
p = n//4
M = 2**20
print('native, fine, parent, B/record, MiB/field, MiB/pair:', n, p, n//16, 32, p*32/M, p*64/M)
print('sector layout  residentMiB  warmWriteMiB  coldWriteMiB  fitReadMiB  RGB-order-bin pairs/probe')
for k, order in ((8, 3), (16, 4)):
    b = k*12*n/M
    print(k, b, b/4, b, b, k*order)
print('parent layout: residentMiB, cold workload directional records, quarter refresh records,')
print('parent taps/accepted full publication, logical read MiB, trace segments, order-bin pairs/probe:')
print(n//16*16*8/M, n//16*16, n//16*16//4, p*64, p*64*8/M, p*64, 64*4)
print('existing CH pair(s) resident, separate extra pair, both candidate writes, previous display read MiB:')
print(4*p*32/M, 2*p*32/M, 2*p*32/M, p*32/M)
print('naive 8-sector fractionally shifted 2x2 gather: unique native cells max, loads/probe, read MiB')
print(9, 9*8, 9*8*12*p/M)
print('reader bytes/sample, RGB-scalar weight products (9 decoded triplets, naive 2D sum)')
for taps in (4, 16):
    print(taps, taps*32, taps*9*3)
