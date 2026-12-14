"""Fixed-pitch RDF, bond order and grid-support diagnostics on retained GPU rows."""
import csv
import hashlib
from pathlib import Path
import struct
import sys

import numpy as np
from scipy.signal import find_peaks
from scipy.spatial import cKDTree

here = Path(__file__).resolve().parent
edges = np.r_[0.,np.arange(.0125,1.51,.025)]
centres = (edges[1:]+edges[:-1])/2
annuli = np.pi*np.diff(edges**2)


def support(x):
    # Reconstruct one water-only (or magma-only) deposit/gather in float64.
    base = np.floor(x).astype(int)
    u = x-base
    w = np.stack([.5*(1-u)**2,.75-(u-.5)**2,.5*u**2],1)
    weights = (w[:,:,0,None]*w[:,None,:,1]).reshape(-1,9)
    nodes = (base[:,0,None,None]+np.arange(-1,2)[None,:,None])*2048 + base[:,1,None,None]+np.arange(-1,2)
    nodes = nodes.reshape(-1,9)-nodes.min()
    grid = np.bincount(nodes.ravel(),.25*weights.ravel())
    return (grid[nodes]*weights).sum(1)


def metrics(x,v,mask):
    tree = cKDTree(x)
    dist,ids = tree.query(x,7)
    nn = dist[:,1]
    pairs = tree.query_pairs(1.513,output_type='ndarray')
    a,b = pairs.T
    delta = x[a]-x[b]
    d = np.linalg.norm(delta,axis=1)
    directed = mask[a].astype(int)+mask[b].astype(int)
    hist = np.histogram(d,edges,weights=directed)[0]
    g = hist/(mask.sum()*4*annuli)
    smooth = np.convolve(g,[.25,.5,.25],'same')
    peaks = find_peaks(smooth,height=1.10,prominence=.15)[0]
    peaks = peaks[(centres[peaks]>=.1)&(centres[peaks]<=.8)]
    band = (centres>=.4-1e-8)&(centres<=.6+1e-8)
    def degree(test):
        return np.bincount(pairs[test].ravel(),minlength=len(x))
    ring = degree((d>=.45)&(d<=.55))
    stat = lambda z: np.mean(z[mask])
    def bonds(k):
        vectors = x[ids[:,1:k+1]]-x[:,None]
        angles = np.arctan2(vectors[:,:,1],vectors[:,:,0])
        psi = abs(np.exp(1j*k*angles).mean(1))
        return stat(psi),stat(ring==k),stat((ring==k)&(nn>=.45)&(psi>=.8))
    psi4,f4,l4 = bonds(4)
    psi6,f6,l6 = bonds(6)
    vol = support(x)
    near = (d>0)&(d<=.5)
    approach = -(delta[near]*(v[a[near]]-v[b[near]])).sum(1)/d[near]
    return dict(n=int(mask.sum()),rms=np.sqrt(stat((v*v).sum(1))),
                first_peak=centres[peaks[0]] if len(peaks) else '-',
                band_peak=centres[band][np.argmax(smooth[band])],g50=g[20],
                contact_g=directed[(d>=.45)&(d<=.55)].sum()/(mask.sum()*4*np.pi*(.55**2-.45**2)),
                psi4=psi4,psi6=psi6,f4=f4,f6=f6,l4=l4,l6=l6,ordered=l4+l6,
                nn10=np.percentile(nn[mask],10),nn50=np.median(nn[mask]),nn90=np.percentile(nn[mask],90),
                nn_below45=stat(nn<.45),nn_ring=stat((nn>=.45)&(nn<=.55)),nn_above55=stat(nn>.55),
                rows25=int((nn[mask]<.25).sum()),pairs25=int(((d<.25)&mask[a]&mask[b]).sum()),
                pairs45=int(((d<.45)&mask[a]&mask[b]).sum()),mean_bonds=stat(ring),
                zmax=int(degree(d<=.5)[mask].max()),max_approach=approach.max(initial=0),
                grid_mean=stat(vol),grid_over=stat(vol>1),
                far_grid_over=int(((nn>.55)&(vol>1)&mask).sum()),
                far_slow=int(((nn>.55)&(np.linalg.norm(v,axis=1)<.05)&mask).sum()),
                close_no_feedback=int(((nn<.45)&(vol<=1)&mask).sum())),g


def main(study,pool,out,tags):
    out.mkdir(exist_ok=True)
    with (out/'metrics.csv').open('w') as stream,(out/'rdf.csv').open('w') as bins:
        table = csv.writer(stream,lineterminator='\n')
        rdf = csv.writer(bins,lineterminator='\n')
        key = 'bed tag liquid tick region water_or_magma_sha256'.split()
        rdf.writerow(key+[f'{r:.5f}' for r in centres])

        def record(fields,x,v,mask):
            values,g = metrics(x,v,mask)
            if not stream.tell():
                table.writerow(key+list(values))
            table.writerow(fields+[round(z,7) if not isinstance(z,str) else z for z in values.values()])
            rdf.writerow(fields+list(np.round(g,6)))
            return values

        # Perfect square and triangular controls at the same nominal area.
        for kind in ('square','triangle'):
            i,j = np.mgrid[:48,:48].reshape(2,-1)
            x = np.column_stack([i,j])*.5
            if kind=='triangle':
                x = np.column_stack([i+.5*(j%2),j*np.sqrt(3)/2])*np.sqrt(.5/np.sqrt(3))
            valid = (i>4)&(i<43)&(j>4)&(j<43)
            stats = record(['control',kind,'-',0,'bulk','-'],x,np.zeros_like(x),valid)
            assert stats['ordered']==1 and stats['first_peak']!='-'

        for tag in tags:
            for material,offset in [('water',3072),('magma',6144)]:
                for bed in ('pool','pachinko'):
                    for t in (0,90,178,179,180,181,182,360,660,3480):
                        if bed=='pool':
                            snapshot = (pool/tag/f'lab_{material}_tick_{t:04d}.pprbasin').read_bytes()
                            assert snapshot[:52]==struct.pack('<8s9I2f',b'PPRBASIN',1,t,0,48,16,2,3072,96,0,2.5,2.5)
                            data = snapshot[52:]
                        else:
                            folder = study/f'{tag}{t}'
                            assert (folder/'done0').read_text().split()==[str(t),'0']
                            snapshot = (folder/'frozen.pprbasin').read_bytes()
                            assert snapshot[:40]==struct.pack('<8s6Id',b'PPRMATTR',2,12288,12288,96,64,1024,1/3)
                            data = snapshot[40+96*offset:40+96*(offset+3072)]
                        r = np.frombuffer(data,'<f4').reshape(3072,24)
                        assert np.isfinite(r).all() and (r[:,15]==.25).all() and (r[:,21]==1).all()
                        assert (r[:,13]==(.25 if material=='water' else .7)).all()
                        x = r[:,:2].astype(float)
                        v = r[:,2:4].astype(float)*160
                        digest = hashlib.sha256(data).hexdigest()
                        fields = [bed,tag,material,t]
                        record(fields+['all',digest],x,v,np.ones(len(x),bool))
                        if bed=='pool' and t==3480:
                            # Fixed interior rectangle, query the full bed around each centre.
                            u,y = (x-[155 if material=='water' else 275,35]).T
                            mask = (u>=6)&(u<90)&(y>=4)&(y<8)
                            if mask.any():
                                record(fields+['bulk',digest],x,v,mask)


if __name__=='__main__':
    main(Path(sys.argv[1]),Path(sys.argv[2]),Path(sys.argv[3]),sys.argv[4:] or list('OLC'))
