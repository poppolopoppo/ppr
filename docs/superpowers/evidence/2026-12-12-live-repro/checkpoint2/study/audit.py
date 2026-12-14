"""Current-map sample attribution and matched empty-space controls."""
import csv
import hashlib
import sys
from pathlib import Path
import numpy as np
from scipy import ndimage as nd
from scipy.spatial import cKDTree
from capture import ticks, here
from radius import thresholds
sys.path.insert(0, str(here.parent/'rendering'))
from contributions import load, quarter_peak, materials

root = Path(sys.argv[1])
tag = sys.argv[2]
wide_lamp = sys.argv[3:] == ['--wide-lamp']
if wide_lamp:
    assert tag == 'O'
out = here.parent/'contact32'/'audit' if wide_lamp else here/tag
out.mkdir(exist_ok=True)


def table(name, header):
    f = (out/(name+'.csv')).open('w')
    w = csv.writer(f, lineterminator='\n')
    w.writerow(header.split())
    return w.writerow


state = table('state', 'tick mode phase terrain frozen rows conic history camera samples hdr')
sim = table('simulation', 'tick liquid occupied detached void largest void4')
metric = table('coverage', 'tick mode material area perimeter small large largest air label visibility density unsupported_label supported_core sites lost gained rgb_mae')
detail = table('openings', 'tick mode material id x y count area span unsupported label visibility density unsupported_label supported_core terrain air pocket raw_absent raw_depth raw_density raw_other')
ctrl = table('controls', 'tick mode material kind probes flagged covered first_x first_y distance alpha')
causes = table('stages', 'tick mode material size absent depth density other terrain air support defect_sites defects lost_resolve')
paired = table('paired', 'tick mode material id total remaining alpha_area_before alpha_area_after')


def digest(p):
    return hashlib.sha256(p.read_bytes()).hexdigest()


def probe(t, name, xy):
    sizes = []
    for phase in ((0,0), (.5,0), (0,.5), (.5,.5)):
        grid = np.zeros((212,212), bool)
        centers = xy*2 + 4 - phase
        for offset in ((0,0), (0,1), (1,0), (1,1)):
            nodes = np.floor(centers) + offset
            grid[tuple(nodes[np.linalg.norm(nodes-centers, axis=1) <= .75].astype(int).T)] = True
        full = np.ones((3,3))
        holes = nd.binary_fill_holes(grid, full) & ~grid
        sizes.append(holes.sum()/4)
        if phase == (0,0):
            bulk = np.bincount(nd.label(grid,full)[0].ravel())[1:].max()
            largest = np.bincount(nd.label(holes,full)[0].ravel())[1:].max(initial=0)/4
            stats = [grid.sum(), grid.sum()-bulk, sizes[0], largest]
    sim([t,name,*stats,np.mean(sizes)])


def regions(x,y,dist,pitch):
    # Distance from the authored terrain rectangles, in basin coordinates.
    lamp = (32,84,32,4) if wide_lamp else (40,84,16,2)
    rects = [(0,0,96,2),(0,0,2,80),(94,0,2,80),lamp,
             (28,52,8,2),(28,40,8,2),*((i,j,6,2) for i in (17,41) for j in (16,28))]
    ds = [np.hypot(np.maximum(abs(x-a-w/2)-w/2,0),np.maximum(abs(y-b-h/2)-h/2,0))
          for a,b,w,h in rects]
    wall = np.minimum.reduce(ds[:4])
    bar = np.minimum.reduce(ds[4:])
    free = np.minimum(wall,bar) > 0
    clear = free & (dist > .5)
    interior = clear & (np.minimum(wall,bar) > 1)
    voids = nd.label((dist > .375) & free, np.ones((3,3)))[0]
    sizes = np.bincount(voids.ravel())
    bubble = interior & (sizes[voids] <= 4*pitch**2) & (sizes[voids] >= .5*pitch**2)
    # Require two disjoint physical components flanking an exterior channel.
    labels = nd.label((dist <= .375) & free, np.ones((3,3)))[0]
    labels[np.bincount(labels.ravel())[labels] < 2*pitch**2] = 0
    step = round(1.15*pitch)
    a,b = (nd.shift(labels,(0,i),order=0) for i in (-step,step))
    streams = interior & (voids == voids[0,0]) & (a*b > 0) & (a != b)
    return {'streams':streams, 'bubble':bubble, 'wall':clear & (wall<=1) & (dist<1),
            'splitter':clear & (bar<=1) & (dist<1),
            'wake':(abs(x-32)<1.5)&(abs(y-46)<1.5),
            'old':(abs(x-32)<1.5)&(abs(y-40)<1.5)}, free, np.minimum(wall,bar)


def audit(t,m):
    d = root/f'{tag}{t}'
    ref = root/f'C{t}' if tag not in 'OLC' else d
    s,l,raw,f,h,rows,conic,phase,scale,res = load(d,t,m)
    cam = d/f'stage{m}.camera'
    assert cam.read_bytes() == (root/('O0' if wide_lamp else 'C0')/cam.name).read_bytes()
    matrix = np.fromfile(cam,'f',count=16).reshape(4,4).astype(float)
    revision = int.from_bytes(cam.read_bytes()[64:],'little')
    files = ['frozen.pprbasin',*[f'stage{m}.'+i for i in ('rows','conic','history')]]
    for fn in files:
        assert (d/fn).read_bytes() == (ref/fn.replace(f'stage{m}.','stage0.')).read_bytes(), (d,fn)
    state([t,m,phase,revision,*map(digest,[*(d/i for i in files),cam,d/f'stage{m}.samples',d/f'stage{m}3'])])
    live = np.fromfile(d/files[0],'f',count=12288*24,offset=40).reshape(-1,24)
    moving = rows[np.isin(rows[:,3].view('I')%4096,list(materials))]
    assert np.max(abs(moving[:,:2]*3-(live[:,:2]-3))) < .00015
    base = load(ref,t,m) if d != ref else None
    # Density lattice texel centres at i+.5, clipped quarter centre at .25 or .75.
    def axis(k, rec):
        size = l.shape[1-k]
        raster = rec[:,k]+1.25-.5*((rec[:,2].astype(int)>>k)&1)
        return 3*((2*raster/size-1)*(1-2*k)*(matrix[3,3]+.25)
                  -matrix[3,k]-.25*matrix[2,k])/matrix[k,k]
    sx, sy = axis(0,s[0]),axis(1,s[:,0])
    pitch = 1/np.mean(np.diff(sx))
    assert abs(pitch-2*float((d/f'stage{m}.txt').read_text().split()[3])) < .001
    for i,(mat,name) in enumerate(materials.items()):
        origin = 32+120*i
        u,v = np.searchsorted(sx,[origin-1,origin+97])
        a,b = np.searchsorted(-sy,[-119,-31])
        roi = s[a:b,u:v]
        vis = roi[...,11]>0
        alpha = roi[...,11]
        yy,xx = np.mgrid[a:b,u:v]
        rgb = h[yy//scale,xx//scale,:3].astype(float)
        other = base[0][a:b,u:v] if base else roi
        orig = other[...,11]>0
        mae = np.mean(abs(rgb-base[4][yy//scale,xx//scale,:3])) if base else 0
        holes,n = nd.label(nd.binary_fill_holes(vis) & ~vis)
        counts = np.bincount(holes.ravel())
        big = (holes>0)&(counts[holes]>4)
        key = [t,m,name]
        totals = np.zeros(6,int)
        if mat in (62,75):
            xy = live[moving[:,3].view('I')%4096==mat,:2].astype(float)-[origin+3,35]
            if not m:
                probe(t,name,xy)
            x,y = np.meshgrid(sx[u:v]-origin,sy[a:b]-32)
            dist = cKDTree(xy).query(np.stack([x,y],-1))[0]
            controls,free,terrain = regions(x,y,dist,pitch)
            supported = (dist<=.375)&free
            if not m and tag in ('O','L','C'):
                hit = supported & big
                assert np.all(terrain[hit]<=1) and np.all(roi[...,7][hit]>0)
            # Candidate internal separations: a large closed pocket even after
            # removing terrain-adjacent samples. Exclude exterior channels by
            # requiring the physical void to be enclosed independently.
            void = nd.binary_fill_holes(dist<=.375,np.ones((3,3))) & (dist>.375)
            pockets = nd.label(void & big & (terrain>1))[0]
            sizes = np.bincount(pockets.ravel())
            suspect = (pockets>0) & (sizes[pockets]>4*pitch**2)
            flags = suspect | (big & supported & (terrain>1))
            for kind,mask in controls.items():
                if kind in ('old','wake') and mat!=62:
                    continue
                negative = mask if kind in ('old','wake') else mask & ~orig & (other[...,4]==0)
                hit = negative & (vis | (roi[...,4]>0))
                pos = np.flatnonzero(hit)
                example = [round(z.flat[pos[0]],5) for z in (x+origin,y+32,dist,alpha)] if len(pos) else []
                ctrl(key+[kind,negative.sum(),(negative & flags).sum(),hit.sum(),*example])
            for size,sites in [('large',big),('small',(holes>0)&~big)]:
                z = roi[sites]
                j,k = z[:,1].astype(int),z[:,0].astype(int)
                taps = (j[:,None]+[0,0,1,1], k[:,None]+[0,1,0,1])
                selected = (l[taps]%4096==mat).any(1)
                low = quarter_peak(f[taps],z[:,2].astype(int)) <= thresholds.get(tag,5/28)
                depth = selected & (z[:,7]>0)
                density = selected & ~depth & low
                lost = 0
                if res is not None:
                    route = res[a:b,u:v]
                    lost = (vis & (route[...,0]==1) & (route[...,1]==0)).sum()
                causes(key+[size,(~selected).sum(),depth.sum(),density.sum(),(selected&~depth&~density).sum(),
                            (~free&sites).sum(),(sites&free&~supported).sum(),(sites&supported).sum(),
                            (sites&suspect).sum(),len(np.unique(pockets[sites&suspect])),lost])
            original = nd.label(nd.binary_fill_holes(orig)&~orig)[0]
            for idx,sl in enumerate(nd.find_objects(original),1):
                group = original[sl]==idx
                if group.sum()>4:
                    paired(key+[idx,group.sum(),(~vis[sl]&group).sum(),round(other[...,11][sl][group].sum(),5),
                                round(alpha[sl][group].sum(),5)])
            r = roi[big]
            j,k = r[:,1].astype(int),r[:,0].astype(int)
            taps = (j[:,None]+[0,0,1,1], k[:,None]+[0,1,0,1])
            matching = (l[taps]%4096==mat).any(1)
            low = quarter_peak(f[taps],r[:,2].astype(int)) <= thresholds.get(tag,5/28)
            ok = supported[big]
            depth = matching & (r[:,7]>0)
            masks = [~ok,ok&~matching,ok&matching&(~low|depth),ok&matching&low&~depth,~ok&~matching,
                     free[big] & (dist[big] <= np.sqrt(.25/np.pi)),~free[big],free[big]&~ok,suspect[big],
                     ~matching,depth,matching&low&~depth,matching&~low&~depth]
            bins = np.array([np.bincount(holes[big][mask],minlength=n+1) for mask in masks])
            totals = bins.sum(1)[:6]
            assert totals[:4].sum()==big.sum()
            for idx,sl in enumerate(nd.find_objects(holes),1):
                if counts[idx]>4:
                    span = max(z.stop-z.start for z in sl)/pitch
                    detail(key+[idx,u+sl[1].start,a+sl[0].start,counts[idx],round(counts[idx]/pitch**2,5),
                                round(span,5),*bins[:,idx]])
        metric(key+[round(alpha.sum()/pitch**2,4),round(sum(np.diff(vis,axis=j).sum() for j in (0,1))/pitch,3),
                    ((counts[1:]<=4)).sum(),(counts[1:]>4).sum(),round(counts[1:].max(initial=0)/pitch**2,5),
                    *totals,vis.sum(),(orig&~vis).sum(),(~orig&vis).sum(),round(mae,7)])


for t in ticks:
    if (root/f'{tag}{t}').exists():
        for m in range(6):
            audit(t,m)
