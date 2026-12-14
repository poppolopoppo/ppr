"""Verify physical pockets at 1/50 cell and stream separation on a row graph."""
import csv
import sys
from pathlib import Path
import numpy as np
from scipy import ndimage as nd
from scipy.spatial import cKDTree
from scipy.sparse.csgraph import connected_components
from capture import ticks, here
sys.path.insert(0,str(here.parent/'rendering'))
from contributions import load

root = Path(sys.argv[1])
with (here/'witness.csv').open('w') as stream:
    w = csv.writer(stream,lineterminator='\n')
    w.writerow('tick liquid x y world_x world_y distance kind area C R0 R35'.split())
    for t in ticks:
        d = root/f'C{t}'
        s,l,*_ = load(d,t,0)
        m = np.fromfile(d/'stage0.camera','f',count=16).reshape(4,4).astype(float)
        live = np.fromfile(d/'frozen.pprbasin','f',count=12288*24,offset=40).reshape(-1,24)
        alphas = [s[...,11]]+[load(root/f'{tag}{t}',t,0)[0][...,11].copy() for tag in ('R0','R35')]
        for mat,off in [('water',3072),('magma',6144)]:
            p = live[off:off+3072,:2]-3
            tree = cKDTree(p)
            origin = 152 if mat=='water' else 272
            y,x = np.nonzero(nd.binary_fill_holes(s[...,11]>0)&(s[...,11]==0)&(s[...,4]==0))
            q = np.stack([x,y],-1)
            def world(pixel):
                ndc = ((pixel+10.5)/l.shape[::-1]-1)*[1,-1]
                return 3*(ndc*(m[3,3]+.25)-m[3,:2]-.25*m[2,:2])/m.diagonal()[:2]

            xy = world(q)
            dist = tree.query(xy)[0]
            # One local maximum per pocket; exclude terrain within 1 cell.
            maxima = np.zeros(s.shape[:2])
            maxima[y,x] = np.where(dist<3,dist,0)
            choose = (dist>.5)&(dist<1.51)&(dist==nd.maximum_filter(maxima,5)[y,x])
            for idx in np.flatnonzero(choose):
                a,b = xy[idx]
                if not origin+3<a<origin+93 or not 35<b<111:
                    continue
                if any(abs(a-origin-i)<w+1 and abs(b-j)<2 for i,j,w in
                       [(32,85,4),(32,73,4),(20,61,3),(44,61,3),(20,49,3),(44,49,3)]):
                    continue
                z = np.arange(-150,151)/50
                patch = np.stack(np.meshgrid(z+a,z+b),-1)
                groups = nd.label(tree.query(patch)[0]>.375,np.ones((3,3)))[0]
                bubble = groups==groups[150,150]
                area = bubble.sum()/2500
                if not .25<=area<=4 or bubble[[0,-1]].any() or bubble[:,[0,-1]].any():
                    continue
                w.writerow([t,mat,x[idx],y[idx],a,b,dist[idx],'bubble',area,*[v[y[idx],x[idx]] for v in alphas]])
            if t==180 and mat=='magma':
                labels = connected_components(tree.sparse_distance_matrix(tree,.75),directed=False)[1]
                u,v = 907,433
                a,b = world(np.array([u,v]))
                left,right = tree.query([[a-1.15,b],[a+1.15,b]])[1]
                assert labels[left]!=labels[right]
                for i in range(2):
                    ax = world(np.array([u+i,v]))[0]
                    w.writerow([t,mat,u+i,v,ax,b,tree.query([ax,b])[0],'stream','',*[z[v,u+i] for z in alphas]])
