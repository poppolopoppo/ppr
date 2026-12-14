"""Measure the two live O beds. Do not infer force reversals from tick endpoints."""
import csv
import hashlib
from pathlib import Path
import struct
import sys

import numpy as np
from scipy import ndimage
from scipy.sparse.csgraph import connected_components
from scipy.spatial import cKDTree

here = Path(__file__).resolve().parent
sys.path.insert(0, str(here.parent/'lattice'))
sys.path.insert(0, str(here.parent/'character'))
from measure import metrics, centres
from character import TICKS


def digest(data):
    return hashlib.sha256(data).hexdigest()


def snapshots(root, ticks):
    with (here.parent/'study/O/state.csv').open() as archive:
        cameras = {int(r['mode']): r['camera'] for r in csv.DictReader(archive) if r['tick']=='0'}
    for tick in ticks:
        folder = root/f'O{tick}'
        data = (folder/'frozen.pprbasin').read_bytes()
        assert len(data) == 40+12288*160
        assert data[:40] == struct.pack('<8s6Id', b'PPRMATTR', 2, 12288, 12288, 96, 64, 1024, 1/3)
        for mode in range(6):
            assert (folder/f'done{mode}').read_text().split() == [str(tick), str(mode)]
            assert digest((folder/f'stage{mode}.camera').read_bytes()) == cameras[mode]
            for suffix in ('.rows', '.conic', '.history'):
                assert (folder/f'stage{mode}{suffix}').read_bytes() == (folder/f'stage0{suffix}').read_bytes()

        rows = np.frombuffer(data, '<f4', count=12288*24, offset=40).reshape(-1,24)
        inv = np.frombuffer(data, '<u8', offset=40+12288*96).reshape(-1,8)
        assert np.isfinite(rows).all()
        identity = digest(inv[:,[0,3,4,7]].tobytes()+rows[:,[13,15]].tobytes())
        if tick == 0:
            seed = identity
        assert identity == seed
        yield tick, digest(data), identity, rows


def measure(bed, root, ticks):
    with (here/f'{bed}.csv').open('w') as stream, (here/f'{bed}-rdf.csv').open('w') as bins:
        rdf = csv.writer(bins, lineterminator='\n')
        rdf.writerow(['tick','liquid', *np.round(centres,5)])
        for tick, snapshot, identity, rows in snapshots(root, ticks):
            for name, offset, mass in [('water',3072,.25),('magma',6144,.70)]:
                liquid = rows[offset:offset+3072]
                assert (liquid[:,13] == mass).all() and (liquid[:,15] == .25).all()
                assert (liquid[:,21] == 1).all()
                x = liquid[:,:2].astype(float)
                v = liquid[:,2:4].astype(float)*160
                stats, g = metrics(x, v, np.ones(len(x),bool))
                rdf.writerow([tick, name, *np.round(g,6)])

                # Same coordinate convention as bucketKey; count distinct unordered
                # candidate pairs, not confirmed contacts after visibility checks.
                a,b = cKDTree(x).query_pairs(.5, output_type='ndarray').T
                buckets = np.floor(x/6).astype(int)
                cross = (buckets[a] != buckets[b]).any(1)
                approaching = ((x[a]-x[b])*(v[a]-v[b])).sum(1) < 0
                _, counts = np.unique(buckets, axis=0, return_counts=True)
                record = dict(tick=tick, liquid=name, snapshot=snapshot, inventory=identity,
                              rows=digest(liquid.tobytes()), pairs=len(a), cross=int(cross.sum()),
                              approaching_cross=int((cross & approaching).sum()), peak_bucket=int(counts.max()))
                record.update({k:round(z,7) if not isinstance(z,str) else z for k,z in stats.items()})
                if not stream.tell():
                    table = csv.DictWriter(stream, fieldnames=list(record), lineterminator='\n')
                    table.writeheader()
                table.writerow(record)


def air(root):
    # These coordinates were chosen on C, not O. Report their actual status
    # on O alongside fresh O pocket/stream probes from the full audit.
    with (here/'air.csv').open('w') as stream:
        out = csv.writer(stream, lineterminator='\n')
        out.writerow(['tick','wake_clearance','c_bubble_clearance','c_bubble_enclosed_area',
                      'magma_components_ge_8_rows'])
        for tick in TICKS:
            rows = np.fromfile(root/f'O{tick}/frozen.pprbasin','<f4',offset=40,count=12288*24).reshape(-1,24)
            water = rows[3072:6144,:2].astype(float)-3
            magma = rows[6144:9216,:2].astype(float)-3
            gap = np.maximum(abs(water-[184,78])-1.5,0)
            wake = np.linalg.norm(gap,axis=1).min()
            distance = area = streams = ''
            if tick in (300,3480):
                tree = cKDTree(water if tick==300 else magma)
                centre = [199.995,36.893] if tick==300 else [279.998,38.426]
                axis = np.arange(-150,151)/50
                points = np.stack(np.meshgrid(axis,axis),axis=-1)+centre
                distances = tree.query(points)[0]
                distance = distances[150,150]
                groups = ndimage.label(distances>.375,np.ones((3,3)))[0]
                bubble = groups==groups[150,150]
                enclosed = distance>.375 and not bubble[[0,-1]].any() and not bubble[:,[0,-1]].any()
                area = bubble.sum()/2500 if enclosed else 0
            if tick==180:
                tree = cKDTree(magma)
                labels = connected_components(tree.sparse_distance_matrix(tree,.75),directed=False)[1]
                streams = (np.bincount(labels)>=8).sum()
            out.writerow([tick,wake,distance,area,streams])


if __name__ == '__main__':
    measure('flat', Path(sys.argv[1]), (0,3480))
    if len(sys.argv) > 2:
        measure('pachinko', Path(sys.argv[2]), TICKS)
        air(Path(sys.argv[2]))
