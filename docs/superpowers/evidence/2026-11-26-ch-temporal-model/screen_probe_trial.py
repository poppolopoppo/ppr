"""Static screenshot/lighting surrogate, interior samples only. See the design note.
Supply the NVIDIA STBN.zip named there. No engine buffers or GPU timing implied.
"""
import hashlib
from io import BytesIO
from pathlib import Path
import sys
from zipfile import ZipFile

import numpy as np
from PIL import Image

from publication_capture import CAP, OUTER, LAMPS, Y, load


def bilerp(a, x, y):
    x = np.clip(x, 0, a.shape[1]-1)
    y = np.clip(y, 0, a.shape[0]-1)
    i, j = x.astype(int), y.astype(int)
    k, l = np.minimum(i+1, a.shape[1]-1), np.minimum(j+1, a.shape[0]-1)
    u, v = (x-i)[:, None], (y-j)[:, None]
    return (1-v)*((1-u)*a[j,i]+u*a[j,k]) + v*((1-u)*a[l,i]+u*a[l,k])


class Receiver:
    """Keep the fitted face's texture/post residual fixed; move its bilinear light."""
    def __init__(self, photo, camera, scale):
        self.photo, self.camera, self.scale = photo, camera, scale
        self.fields = []
        xx = camera[0]+(2*np.arange(640)+1)/scale
        yy = camera[1]+(719-2*np.arange(360))/scale
        nodes = np.arange(-1,11,2)
        for cx,cy in OUTER:
            x,y = xx-cx+4.5, yy-cy+4.5
            i,j = (x>.4)&(x<8.6), (y>.4)&(y<8.6)
            bx = np.maximum(1-abs(x[i,None]-nodes)/2,0)
            by = np.maximum(1-abs(y[j,None]-nodes)/2,0)
            self.fields.append(np.einsum("ai,ijc,bj->abc",np.linalg.pinv(by),
                               photo[np.ix_(j,i)],np.linalg.pinv(bx),optimize=True))

    def at(self, x, y):
        s = self.scale
        wx,wy = self.camera[0]+x/s, self.camera[1]+(720-y)/s
        address = (np.floor(8*wy).astype(int)%128, np.floor(8*wx).astype(int)%128)
        fixed = bilerp(self.photo,(x-1)/2,(y-1)/2)
        patches = []
        for K,(cx,cy) in zip(self.fields,OUTER):
            u,v = wx-cx+4.5,wy-cy+4.5
            inside = (u>.4)&(u<8.6)&(v>.4)&(v<8.6)
            if np.any(inside):
                a,b = (u[inside]+1)/2,(v[inside]+1)/2
                patches.append((K,inside,a,b,fixed[inside]-bilerp(K,a,b)))

        def sample(d):
            dx,dy = np.broadcast_arrays(d[...,0],d[...,1],x)[0:2]
            c = bilerp(self.photo,(x+s*dx-1)/2,(y-s*dy-1)/2)
            for K,inside,a,b,residual in patches:
                c[inside] = residual+bilerp(K,a+dx[inside]/2,b+dy[inside]/2)
            return np.maximum(0,c)
        return address, sample


class Sites:
    def __init__(self, camera, scale, time):
        y,x = np.indices((360,640))
        wx,wy = camera[0]+(2*x+1)/scale,camera[1]+(719-2*y)/scale
        ids = np.arange(360*640).reshape(360,640)
        self.chords = [[],[]]
        for cx,cy in OUTER:
            for p,z,stride in ((wx-cx+4.5,wy-cy+4.5,1),(wy-cy+4.5,wx-cx+4.5,640)):
                core=(p>1+4/scale)&(p<7-4/scale)&(z>1)&(z<7)
                for group,sel in zip(self.chords,(abs(p%2-1)<1.1/scale,abs(p%2-1)>1-1.1/scale)):
                    mid=ids[core&sel]
                    group.append(np.stack((mid-2*stride,mid,mid+2*stride),axis=1))
        self.rings=[]
        for r in (38,42,46):
            th=np.arange(720)*np.pi/360
            x=(LAMPS[1,0]+r*np.cos(th)-camera[0])*scale
            y=720-(LAMPS[1,1]+r*np.sin(th)-camera[1])*scale
            good=(x>80)&(x<1248)&(y>40)&(y<697)&~((x>930)&(y<380))
            if time=="200942":
                good &= ~((x>635)&(y<110))
            th=th[good]
            x,y=(x[good]-1)/2,(y[good]-1)/2
            i,j=x.astype(int),y.astype(int)
            u,v=x-i,y-j
            taps=np.stack([ids[j+b,i+a] for b in (0,1) for a in (0,1)],axis=1)
            weights=np.stack([(v if b else 1-v)*(u if a else 1-u)
                              for b in (0,1) for a in (0,1)],axis=1)
            design=np.stack([np.ones_like(th)]+[fn(k*th) for k in (1,2,3,8)
                            for fn in (np.sin,np.cos)],axis=1)
            self.rings.append((taps,weights,np.linalg.pinv(design)[-2:]))
        groups=[np.concatenate(a) for a in self.chords]
        self.ids=np.unique(np.concatenate([a.ravel() for a in groups]+[a.ravel() for a,_,_ in self.rings]))
        self.chords=[np.searchsorted(self.ids,a) for a in groups]
        self.rings=[(np.searchsorted(self.ids,a),w,b) for a,w,b in self.rings]
        self.core=np.unique(np.concatenate([a[:,1] for a in self.chords]))

    def score(self, title, frames):
        values=frames@Y
        avg=values.mean(axis=0)
        def knees(y):
            return [np.percentile(abs(y[a[:,0]]+y[a[:,2]]-2*y[a[:,1]])/2,95) for a in self.chords]
        amplitudes=[np.linalg.norm(b@((avg[a]*w).sum(1))) for a,w,b in self.rings]
        sparkle=values[:,self.core].std(axis=0)
        print(f"{title:18s}",*(f"{v:.6f}" for v in (*knees(avg),np.median([knees(y)[0] for y in values]),
              *amplitudes,np.sqrt(np.mean(sparkle**2)),np.percentile(sparkle,95))))


def stencil(sites, phase):
    # Literal interior stencil from hable_temporal.slang, with RGB bounds.
    patterns = [
        ([(-1,0,0),(0,0,0),(0,-1,2),(0,0,2),(-1,0,1),(0,0,1),(0,1,0)],
         [(0,1,2,3),(1,),(4,5,2,3),(4,5,1,6)]),
        ([(0,0,0),(1,0,0),(0,-1,3),(0,0,3),(0,-1,1),(0,0,1),(-1,0,1)],
         [(0,1,2,3),(0,1,4,5),(6,5,2,3),(5,)]),
        ([(0,0,2),(1,0,2),(0,0,0),(0,1,0),(-1,0,3),(0,0,3),(0,1,2)],
         [(0,),(0,1,2,3),(4,5,0,6),(4,5,2,3)]),
        ([(0,0,2),(1,0,2),(0,-1,3),(0,0,3),(0,0,1),(0,1,1),(1,0,3)],
         [(0,1,2,3),(0,1,4,5),(3,),(3,6,4,5)])]
    x,y=sites.ids%640,sites.ids//640
    bx,by=2*x+2*(phase%2),2*y+2*(phase//2)
    residue=(bx//2)%2+(by%4)
    pos=np.array([(3,1),(7,3),(1,5),(5,7)])
    coords=np.empty((len(x),7,2),int)
    for k,(offsets,_) in enumerate(patterns):
        mask=residue==k
        for j,(dx,dy,s) in enumerate(offsets):
            coords[mask,j]=8*(np.stack((bx[mask]//4,by[mask]//4),axis=1)+[dx,dy])+pos[s]
    unique,inv=np.unique(coords.reshape(-1,2),axis=0,return_inverse=True)
    inv=inv.reshape(len(x),7)
    def resolve(rgb):
        c=rgb[inv]
        lum=c@np.array([.25,.5,.25])
        out=np.zeros_like(c[:,0])
        for k,(_,nodes) in enumerate(patterns):
            sel=residue==k
            cs,ls=c[sel],lum[sel]
            total=np.zeros_like(cs[:,0])
            for node in nodes:
                if len(node)==1:
                    total+=cs[:,node[0]]
                else:
                    l,r,u,d=node
                    h=np.maximum(1e-5,abs(ls[:,l]-ls[:,r]))
                    v=np.maximum(1e-5,abs(ls[:,u]-ls[:,d]))
                    w=(v/(h+v))[:,None]
                    total+=(w*(cs[:,l]+cs[:,r])+(1-w)*(cs[:,u]+cs[:,d]))/2
            out[sel]=total/4
        return out,c.min(axis=1),c.max(axis=1)
    # Raster pixel = 4 presentation pixels in these P2 views. Grid shaders
    # consume the padded unjittered VP; the physical guard translation cancels.
    return unique[:,0]/2,unique[:,1]/2,resolve


def run(time, metre, zoom, noise):
    camera=np.array(metre)*3
    scale=120/zoom
    path,=CAP.glob(f"*{time}*.png")
    rgb=load(path)[::2,::2].astype(float)/255
    rgb=np.where(rgb<=.04045,rgb/12.92,((rgb+.055)/1.055)**2.4)
    receiver=Receiver(rgb,camera,scale)
    sites=Sites(camera,scale,time)
    x,y=sites.ids%640,sites.ids//640
    address,sample=receiver.at(2*x+1,2*y+1)
    print(time,"mean knot/mid, median instantaneous knot, A8 r38/42/46, core RMS/p95 temporal SD")
    sites.score("observed",rgb[y,x][None])
    axis=(np.arange(16)+.5)/16-.5
    ideal=sum(sample(np.array([dx,dy])) for dx in axis for dy in axis)/256
    sites.score("box expectation",ideal[None])
    period=len(noise)
    raw=np.array([sample(layer[address]) for layer in noise])
    sites.score("1x jitter only",raw)
    for amount in (0,.5):
        currents=[None]*period
        for phase in range(4):
            sx,sy,resolve=stencil(sites,phase)
            adr,src=receiver.at(sx,sy)
            control=resolve(src(np.zeros(2)))
            for t in range(phase,period,4):
                currents[t]=control if amount==0 else resolve(src(noise[t][adr]))
        for pole in ((.95,) if amount==0 else (.75,.95)):
            state=currents[0][0]
            frames=[]
            for t in range(5*period):
                cur,lo,hi=currents[t%period]
                state=(1-pole)*cur+pole*np.clip(state,lo,hi)
                if t>=4*period:
                    frames.append(state)
            sites.score(f"Hable r{amount} a{pole}",np.asarray(frames))


if __name__=="__main__":
    archive=Path(sys.argv[1])
    assert hashlib.sha256(archive.read_bytes()).hexdigest()=="f262aaa79704b913ad1ac22b11674931c5c16a788688f8ce49ec43d59eb5c747"
    with ZipFile(archive) as z:
        noise=np.array([np.asarray(Image.open(BytesIO(z.read(
            f"STBN/stbn_vec2_2Dx1D_128x128x64_{i}.png"))).convert("RGB"))[:,:,:2] for i in range(64)])/255-.5
    run("020831",(273.113,170.238),19.619,noise)
    run("200942",(283.363,178.386),11.756,noise)
