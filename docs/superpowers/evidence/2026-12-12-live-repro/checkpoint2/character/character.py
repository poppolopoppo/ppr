"""Fail closed on character regression or incomparable current-map snapshots."""
import argparse
import csv
from hashlib import sha256
from pathlib import Path
import struct
import sys

import numpy as np
from scipy.sparse.csgraph import connected_components
from scipy.spatial import cKDTree

HERE = Path(__file__).resolve().parent
SEED = '3254f740dea59849054e3d410974ee703cdfccb029944ac76d0735d9ac40abf1'
CAMERA = '2e23d013c51687fc20ae165a35e054c33088117ef012d873490f5454585c5807'
RELEASE = (89, 90, 91)
IMPACT = (178, 179, 180, 181, 182)
TICKS = (0, 30, 45, 60, *RELEASE, 120, *IMPACT, 240, 300, 359, 360, 361, 480, 660, 3480)

# O-relative guard bands in physical units, not a weighted hole/energy score.
LIMITS = {
    'incoming_rms': (4.5, 4.75),
    'outward': (2.7, 4.1),
    'linger': (0, 24),
    'cleared': (80, 128),
    'slow_bar': (0, 20),
    'up_fraction': (.20, .35),
    'impact_rms': (7.4, 11.1),
    'span95': (80, 96),
    'strings': (0, 1),
}


def require(condition, why):
    if not condition:
        raise ValueError(why)


def water(folder, t, record):
    require((folder/'done0').read_text().split() == [str(t), '0'], folder)
    meta = (folder/'stage0.txt').read_text().splitlines()
    require(meta[0].split()[:3] == [str(t), '0', '12416'] and meta[1]=='971 371 3884', folder)
    require(sha256((folder/'stage0.camera').read_bytes()).hexdigest() == CAMERA, f'{folder}: camera/revision')
    with (folder/'stage0.samples').open('rb') as samples:
        samples.seek(((50*971+50)*4*16+3)*4)
        require(samples.read(4)==struct.pack('<f',3.), f'{folder}: phase')
    data = (folder/'frozen.pprbasin').read_bytes()
    if t == 0:
        require(sha256(data).hexdigest() == SEED, f'{folder}: seed')
    require(data[:40] == struct.pack('<8s6Id',b'PPRMATTR',2,12288,12288,96,64,1024,1/3), f'{folder}: live header')
    require(len(data)==40+12288*(96+64), f'{folder}: snapshot size')
    inventory = np.frombuffer(data,'<u8',offset=40+96*12288).reshape(-1,8)[3072:6144]
    require(np.array_equal(inventory[:,0],np.arange(3073,6145)) and
            ((inventory[:,7] & 65535)==62).all(), f'{folder}: changed water identity/order')
    if record is not None:
        require(record['phase']=='3' and record['terrain']=='1', folder)
        for key, name in [('frozen','frozen.pprbasin'), ('rows','stage0.rows'),
                          ('conic','stage0.conic'), ('history','stage0.history'), ('camera','stage0.camera')]:
            require(sha256((folder/name).read_bytes()).hexdigest()==record[key], f'{folder}: {key}')
    rows = np.frombuffer(data, '<f4', 3072*24, 40+3072*96).reshape(-1,24)
    packed = np.fromfile(folder/'stage0.rows','<f4').reshape(12416,6)[3072:6144]
    require(np.all((packed[:,3].view('<u4') & 4095)==62), f'{folder}: water ID')
    require(np.max(abs(packed[:,:2]*3-(rows[:,:2]-3))) < .00015, f'{folder}: publication')
    require(np.isfinite(rows).all() and (rows[:,[13,15]]==.25).all() and
            (rows[:,21]==1).all() and (rows[:,14]==0).all(), f'{folder}: invalid population')
    return rows


def strings(x, y, vy):
    # Free flight below story 3. Remove the lowest bars and wall margins.
    gap = np.hypot(np.maximum(abs(abs(x)-12)-3,0), np.maximum(abs(y-17)-1,0))
    keep = (x > -29) & (x < 61) & (y >= 12) & (y < 27) & (gap > 1) & (vy < -1)
    points = np.column_stack((x[keep],y[keep]))
    tree = cKDTree(points)
    n, groups = connected_components(tree.sparse_distance_matrix(tree,.75), directed=False)
    hits = []
    for i in np.flatnonzero(np.bincount(groups,minlength=n) >= 14):
        part = points[groups==i]
        width, height = np.ptp(part,axis=0)+.5
        area_width = .25*len(part)/height
        if height >= 10 and height >= 2*width and area_width <= 3:
            hits.append((height,area_width))
    return len(hits), *max(hits, default=(0.,0.))


def evaluate(root, tag, replay, write):
    records = {}
    if replay:
        with (HERE.parent/'study'/tag/'state.csv').open() as file:
            records = {int(r['tick']):r for r in csv.DictReader(file) if r['mode']=='0'}
    frames = {}
    hashes = []
    for t in TICKS:
        rows = water(root/f'{tag}{t}', t, records[t] if replay else None)
        hashes.append(sha256(rows.tobytes()).hexdigest())
        x,y = (rows[:,:2].astype(float)-[187,35]).T
        vx,vy = rows[:,2:4].astype(float).T*160
        speed = np.hypot(vx,vy)
        if not t:
            cohort = (abs(x)<4) & (y<66)
            require(cohort.sum()==128, 'impact cohort')
        bar1 = np.hypot(np.maximum(abs(x)-4,0),np.maximum(abs(y-53)-1,0))
        bar3 = np.hypot(np.maximum(abs(abs(x)-12)-3,0),np.maximum(abs(y-29)-1,0))
        string_count,height,width = strings(x,y,vy)
        near = cKDTree(rows[:,:2]).query(rows[:,:2],2)[0][:,1]
        _,counts = np.unique(np.floor(rows[:,:2]-3),axis=0,return_counts=True)
        frame = dict(outward=np.mean((np.sign(x)*vx)[cohort]), linger=cohort & (bar1<=1),
                     cleared=np.sum(cohort & (y<48)), slow_bar=(bar3<=1) & (speed<2),
                     up_fraction=np.mean(vy>2), rms=np.sqrt(np.mean(speed**2)),
                     span95=np.ptp(np.percentile(x,[2.5,97.5])), strings=string_count,
                     height=height, width=width, close=np.sum(near<.25), mean_J=np.mean(rows[:,12],dtype=float),
                     peak_cell=counts.max(), over_four=np.sum(counts>4), single=np.sum(counts==1))
        frames[t] = frame
        write(tag,t,hashes[-1],frame)

    def median(key, ticks):
        return np.median([frames[t][key] for t in ticks])

    def persistent(key, ticks):
        return np.logical_and.reduce([frames[t][key] for t in ticks]).sum()

    scores = dict(incoming_rms=frames[30]['rms'], outward=frames[60]['outward'],
                  linger=persistent('linger',RELEASE), cleared=median('cleared',RELEASE),
                  slow_bar=persistent('slow_bar',IMPACT), up_fraction=median('up_fraction',IMPACT),
                  impact_rms=median('rms',IMPACT), span95=median('span95',IMPACT),
                  strings=median('strings',IMPACT))
    failed = [k for k,(lo,hi) in LIMITS.items() if not lo<=scores[k]<=hi]
    print(tag, ' '.join(f'{k}={v:.5g}' for k,v in scores.items()), 'FAIL '+','.join(failed) if failed else 'PASS')
    return hashes, failed


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('root', type=Path)
    mode = parser.add_mutually_exclusive_group(required=True)
    mode.add_argument('--replay', action='store_true', help='verify pinned O/L/C controls, expecting L/C rejection')
    mode.add_argument('--candidate', help='capture directory prefix; nonzero exit if any gate fails')
    parser.add_argument('--csv', type=Path, required=True)
    args = parser.parse_args()
    with args.csv.open('w') as stream:
        writer = csv.writer(stream,lineterminator='\n')

        def write(tag,t,digest,frame):
            if stream.tell()==0:
                writer.writerow(['tag','tick','water_sha256',*frame])
            writer.writerow([tag,t,digest,*[v.sum() if isinstance(v,np.ndarray) else round(float(v),7)
                                           for v in frame.values()]])

        if args.replay:
            o,l,c = [evaluate(args.root,tag,True,write) for tag in 'OLC']
            require(not o[1] and l[1]==list(LIMITS)[1:] and l==c and o[0][:2]==l[0][:2], 'control mismatch')
            return 0
        return int(bool(evaluate(args.root,args.candidate,False,write)[1]))


if __name__=='__main__':
    sys.exit(main())
