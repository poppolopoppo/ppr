"""Registered P2 measurements on the two November 25 stills. Run with --source DIR
to rebuild the lossless ROI atlas; no engine or GPU required for replay."""
import argparse
import hashlib
from pathlib import Path
import numpy as np
from PIL import Image, ImageDraw
from artifact import luminance

D=Path(__file__).resolve().parent
S=120/11.756
T=120/5.838
centres=[(876,568),(884,548),(904,540),(924,548),(932,568),(924,588),(904,596),(884,588)]
names="W SW S SE E NE N NW".split()
shadow=(154,264,632,652)
def origin(c):
    return (c[0]-4-3*283.363)*S,720-(c[1]-4-3*178.386)*S
def box(c):
    x,y=origin(c)
    l,t=2*int((x-4)//2),2*int((y-9*S-4)//2)
    return l,t,l+104,t+104
def load(src):
    if src:
        imgs=[]
        for time,digest in [('200942','69a09c4233582f3adcd40460f918f6b47146bcb3063e7572377bd4c50955f3f3'),
                            ('200908','e064322d19fca9ce700212cf5080796b16bf0035bbe3fdbd8bd425b8ac1bebda')]:
            p,=Path(src).glob(f'*{time}*.png')
            assert hashlib.sha256(p.read_bytes()).hexdigest()==digest
            imgs.append(Image.open(p).convert('RGB'))
        atlas=Image.new('RGB',(478,596))
        for i,c in enumerate(centres):
            atlas.paste(imgs[0].crop(box(c)),(104*(i%4),104*(i//4)))
        atlas.paste(imgs[1].crop(shadow),(0,208))
        atlas.save(D/'opaque-rois.png')
        imgs[1].crop((692,264,920,652)).save(D/'opaque-east-roi.png')
    atlas=Image.open(D/'opaque-rois.png')
    return [np.asarray(atlas.crop((i%4*104,i//4*104,i%4*104+104,i//4*104+104))) for i in range(8)],np.asarray(atlas.crop((0,208,478,596)))


def hats(z,nodes):
    return np.maximum(0,1-abs(z[:,None]-nodes)/(nodes[1]-nodes[0]))

def bil(A,x,y,nodes):
    return hats(y,nodes)@A@hats(x,nodes).T

def positions(i):
    l,t,*_=box(centres[i]);x,b=origin(centres[i])
    # One observation per replicated 2x2 block; coordinates refer to its centre.
    return (l+np.arange(1,104,2)-x)/S,(b-t-np.arange(1,104,2))/S

def axisfit(A,z):
    sel=(z>.65)&(z<8.35);z=z[sel]; A=A[sel]
    train=np.arange(len(z))%3!=1
    best=(np.inf,0,0)
    for pitch in np.arange(1.55,2.501,.025):
        for off in np.arange(-.5,.501,.05):
            nodes=1+off+np.arange(-2,8)*pitch
            H=hats(z,nodes)
            R=H@np.linalg.lstsq(H[train],A[train],rcond=None)[0]-A
            best=min(best,(np.mean(R[~train]**2),pitch,off))
    return best

nodes=np.arange(-1.,10.,2)
native=np.arange(.5,9.)
def nearest_basis():
    # Bilinear variation along a side (two endpoint levels per face); tie =
    # lower linear open-cell index, as in hrcFloodExposure. At exterior
    # corners use mean of the two faces, a linear proxy for componentwise max.
    basis=np.zeros((9,9,8))
    for j in range(9):
        for i in range(9):
            dist=[j+1,i+1,9-i,9-j]  # S,W,E,N in ascending seed index
            ks=np.flatnonzero(dist==np.min(dist))
            if min(dist)>1: ks=ks[:1]
            for k in ks:
                a=(i if k in (0,3) else j)/8
                basis[j,i,2*k:2*k+2]=np.array([1-a,a])/len(ks)
    return basis

def down(V):
    return V[:8,:8].reshape(4,2,4,2).mean((1,3))

def native_field(K):
    B=nearest_basis()
    design=np.stack([down(B[:,:,c]) for c in range(8)],axis=-1).reshape(-1,8)
    p=np.linalg.lstsq(design,K.ravel(),rcond=None)[0]
    V=B@p
    # Withhold each of 16 recovered dense nodes, independent of image row fit.
    pred=[]
    for k in range(16):
        keep=np.arange(16)!=k
        pred.append(design[k]@np.linalg.lstsq(design[keep],K.ravel()[keep],rcond=None)[0])
    e=np.mean((pred-K.ravel())**2)**.5
    # Keep fit residual in PHOTO space, not as invented native high frequencies.
    return V,e

def relax(V,n):
    V=V.copy()
    for _ in range(n):
        V[1:-1,1:-1]=(V[:-2,1:-1]+V[2:,1:-1]+V[1:-1,:-2]+V[1:-1,2:])/4
    return V

def rms(a): return np.mean(a*a)**.5
def p95(a):return np.percentile(abs(a),95)
def measures(A,x,y):
    # D2/2 about projected odd cell lines. Four px on either side. Both
    # neighbours and the centre have a dense-only interpolation footprint.
    groups=[[],[],[],[],[]]
    for a,u,v in ((A.T,x,y),(A,y,x)):
        cen=u[2:-2]; core=(cen>1+4/S)&(cen<7-4/S)
        d2=(a[4:]+a[:-4]-2*a[2:-2])*.5
        for g,pos in enumerate((1,0)):
            at=core&(abs((cen-pos+1)%2-1)<1.1/S)
            groups[g].extend(d2[at][:,(v>1)&(v<7)].ravel())
        a2=core&(abs((cen-.5+.5)%1-.5)<1.1/S)
        groups[3].extend(d2[a2][:,(v>1)&(v<7)].ravel())
        groups[4].extend(d2[core][:,(v>1)&(v<7)].ravel())
        valid=(u[1:]>1)&(u[:-1]>1)&(u[1:]<7)&(u[:-1]<7)
        groups[2].extend(np.diff(a,axis=0)[valid][:,(v>1)&(v<7)].ravel())
    return [np.asarray(g) for g in groups]

def study(i,rgb):
    x,y=positions(i); Y=luminance(rgb[::2,::2])
    H,J=hats(x,nodes),hats(y,nodes)
    # Outer 0.4 cells contain post/edge bleed. Nuisance nodes outside the
    # pure interior absorb the mixed/open contributions; never smooth them.
    mx=(x>.4)&(x<8.6);my=(y>.4)&(y<8.6)
    tx=mx&(np.arange(len(x))%3!=1);ty=my&(np.arange(len(y))%3!=1)
    K=np.linalg.pinv(J[ty])@Y[np.ix_(ty,tx)]@np.linalg.pinv(H[tx]).T
    base=J@K@H.T
    hold=(~(ty[:,None]&tx))&((x>1)&(x<7))&((y>1)&(y<7))[:,None]
    # Equal count of constant regions, on the actual containing-block phase.
    nearest=lambda z:np.eye(6)[np.clip(np.floor(z/2).astype(int)+1,0,5)]
    C,F=nearest(x),nearest(y)
    C0=np.linalg.pinv(F[ty])@Y[np.ix_(ty,tx)]@np.linalg.pinv(C[tx]).T
    a=axisfit(Y[:,mx],y); b=axisfit(Y[my].T,x)
    print(names[i],'pitch x,y px / offset at first centre in px',*(round(t,2) for t in [b[1]*S,a[1]*S,b[2]*S,a[2]*S]),
          'heldout constant/linear',*(round(rms(z[hold]-Y[hold]),5) for z in (F@C0@C.T,base)))
    V,cv=native_field(K[1:5,1:5])
    rr=relax(V,8)
    # Only change the modeled term. Published partial/mixed boundary blocks
    # deliberately keep their original value in this conservative surrogate.
    def delta(W):
        k=np.zeros_like(K);k[1:5,1:5]=down(W)-down(V)
        return J@k@H.T
    original=bil(down(V),x,y,nodes[1:5])
    cases={'original':Y,'drawOnlyDense':Y,'relax1':Y+delta(relax(V,1)),
           'relax4':Y+delta(relax(V,4)),'relax8':Y+delta(rr)}
    for nm,W in [('nativeNearestFace',V),('nativeRelax8',rr)]:
        # score only where coarse and native stencils are interior
        cases[nm]=Y+bil(W,x,y,native)-original
    # Direct harmonic extension of the measured perimeter, independent of
    # nearest-side parametric model. Pin actual ring samples; interior inpaint.
    # Here a delta is defined relative to the native sampling of the image.
    u=x.argsort();v=y.argsort()
    Z=np.array([np.interp(native,x[u],row[u]) for row in Y])
    Z=np.array([np.interp(native,y[v],col[v]) for col in Z.T]).T
    cases['perimeterNative']=Y+bil(relax(Z,24)-Z,x,y,native)
    # Full sink-only native replacement: the CURRENT baseline is coarse K,
    # not the native interpolation of screenshot samples. Measured perimeter
    # serves as the open-side Dirichlet proxy; no fitting the interior
    # target. Initialize buried cells with the nearest measured edge.
    Vb=Z.copy()
    for j in range(1,8):
        for k in range(1,8):
            side=int(np.argmin([j,k,8-k,8-j]))
            Vb[j,k]=(Z[0,k],Z[j,0],Z[j,-1],Z[-1,k])[side]
    dist=np.minimum(y,9-y)[:,None]
    dist=np.minimum(dist,np.minimum(x,9-x))
    w=np.clip((dist-.5)/.75,0,1)
    for n in (4,12,24):
        nat=bil(relax(Vb,n),np.clip(x,.5,8.5),np.clip(y,.5,8.5),native)
        cases[f'override{n}']=Y+w*(nat-base)
    def spline_native(q):
        a=abs(q[:,None]-native)
        H=np.where(a<1,(4-6*a*a+3*a**3)/6,np.maximum(2-a,0)**3/6)
        return H/np.maximum(H.sum(1,keepdims=True),1e-15)
    for n in (4,12,24):
        nat=spline_native(y)@relax(Vb,n)@spline_native(x).T
        cases[f'nativeSpline{n}']=Y+w*(nat-base)
    cases['nativeSpline12_sideFit']=Y+spline_native(y)@relax(V,12)@spline_native(x).T-original
    # Directly test reconstruction only, same inferred published values.
    from p1_readers import read
    gx,gy=np.meshgrid((x+1)/2,(y+1)/2)
    cases['terrainCubic']=Y+read(K,gx,gy,'cubic')-base
    # Positive cubic B-spline on central dense nodes only; extrapolate
    # same-side endpoint slopes, rather than fetching open/mixed neighbours.
    # This diagnostic is scored only in [1,7]^2, not an edge-reader design.
    def Bmat(q):
        a=abs((q[:,None]-np.arange(-1,10,2))/2)
        return np.where(a<1,(4-6*a*a+3*a**3)/6,np.maximum(2-a,0)**3/6)
    def smooth_dense(core):
        z=np.pad(core,1,mode='edge')
        z[0,1:-1]=2*core[0]-core[1];z[-1,1:-1]=2*core[-1]-core[-2]
        z[:,0]=2*z[:,1]-z[:,2];z[:,-1]=2*z[:,-2]-z[:,-3]
        return Bmat(y)@z@Bmat(x).T
    for nm,W in [('denseSpline',V),('relax4Spline',relax(V,4))]:
        cases[nm]=Y+smooth_dense(K[1:5,1:5]+down(W)-down(V))-original
    vals={key:measures(A,x,y) for key,A in cases.items()}
    for nm in ('original','relax4','override24','nativeSpline4','nativeSpline12'):
        # All four taps pure only BETWEEN odd centres 1..7. Pull chord
        # support back from the silhouette; keep the interface zone separate.
        rim=[];whole=[]
        for a,u,v in ((cases[nm].T,x,y),(cases[nm],y,x)):
            pos=u[2:-2,None];f=v[None,:]
            chord=(a[4:]+a[:-4]-2*a[2:-2])/2
            ok=(pos>.5)&(pos<8.5)&(f>.4)&(f<8.6)&(abs((pos-1+1)%2-1)<1.1/S)
            pure=(pos>1+4/S)&(pos<7-4/S)&(f>1)&(f<7)
            rim.extend(chord[ok&~pure]);whole.extend(chord[ok])
        print('  rim/whole-face knot95',nm,round(p95(np.array(rim)),6),round(p95(np.array(whole)),6))
    tile=[]
    for l in (1,3,5):
        for b0 in (1,3,5):
            t=Y[np.ix_((y>b0)&(y<b0+2),(x>l)&(x<l+2))]
            tile.append(np.ptp(np.percentile(t,[5,95])))
    print('  dense 9 tiles median in-tile p90 range; side model LOO RMSE vs const;',
          round(np.median(tile),5),round(cv,5),round(K[1:5,1:5].std(),5),
          'knot/off/adjacent-p2 p95',*[round(p95(z),5) for z in vals['original'][:3]])
    for nm in ('relax4','relax8','nativeNearestFace','nativeRelax8','terrainCubic','override24','nativeSpline4','nativeSpline12'):
        inside=(x>1)&(x<7)&((y>1)&(y<7))[:,None]
        print('  ',nm,'knot95 and core p90 contrast retention',round(p95(vals[nm][0]),6),
              round(np.ptp(np.percentile(cases[nm][inside],[5,95]))/np.ptp(np.percentile(Y[inside],[5,95])),3))
    return vals,cases,Y,x,y

def colour(rgb,delta):
    z=rgb.astype(float)/255
    lin=np.where(z<=.04045,z/12.92,((z+.055)/1.055)**2.4)
    Y=luminance(rgb)
    out=lin*(np.maximum(Y+delta,0)/np.maximum(Y,1e-12))[:,:,None]
    return Image.fromarray(np.round(np.clip(np.where(out<=.0031308,12.92*out,1.055*out**(1/2.4)-.055),0,1)*255).astype('u1'))

def run(src):
    faces,gap=load(src);scores=[]
    for lbl,r in [('NW face',faces[-1]),('gap',gap)]:
        print('P2 within-block mismatches xy',lbl,np.sum(np.any(r[:,1::2]!=r[:,::2],axis=2)),
              np.sum(np.any(r[1::2]!=r[::2],axis=2)))
    panel=Image.new('RGB',(4*156,4*177))
    draw=ImageDraw.Draw(panel)
    for i,img in enumerate(faces):
        vals,cases,Y,x,y=study(i,img)
        scores.append(vals)
        # Smoothly return to zero correction at the silhouette; don't draw a
        # spurious rectangle at the limit of the dense-only scoring mask.
        inside=np.clip(np.minimum.reduce([x,9-x])*4,0,1)*np.clip(np.minimum(y,9-y)*4,0,1)[:,None]
        for j in (0,1):
            tile=Image.fromarray(img) if j==0 else colour(img,np.repeat(np.repeat((cases['nativeSpline12']-Y)*inside,2,0),2,1))
            tile=tile.resize((156,156),Image.Resampling.NEAREST)
            X=i%4*156; top=(i//4*2+j)*177
            panel.paste(tile,(X,top+18))
            draw.text((X+4,top+2),names[i]+('  observed' if not j else '  fill substitution'),fill='white')
            if not j:
                for pos in (1,3,5,7):
                    xx=(pos-x[0])*S*1.5+1.5+X; yy=(y[0]-pos)*S*1.5+1.5+top+18
                    draw.line((xx,top+18,xx,top+24),fill='yellow');draw.line((X,yy,X+6,yy),fill='yellow')
    panel.save(D/'opaque-faces.png')
    print('pooled p95 D2/2 at knots, mid-quads, adjacent P2 sample contrast, at native centres, all locations')
    for key in scores[0]:
        print(key,*[f'{p95(np.concatenate([s[key][j] for s in scores])):.7f}' for j in range(5)])
    shadow_study(gap)
    shadow_study(np.asarray(Image.open(D/'opaque-east-roi.png')),692,range(700,893,48))

def shadow_study(rgb,l=shadow[0],strips=range(172,605,48)):
    Y=luminance(rgb[::2,::2]);t=shadow[1]
    ys=t+1+2*np.arange(len(Y));xs=l+1+2*np.arange(Y.shape[1])
    z0=720+3*31.260*T; centers=z0-np.arange(115,96,-2)*T
    im=Image.fromarray(rgb.copy());d=ImageDraw.Draw(im)
    allkn=[]; off=[]; smooth=[];diff=[]; sep=[]; effect=[]; blind=[]; progression=[]
    control=[];width=[]
    for x in strips:
        z=Y[:,(xs>=x)&(xs<x+20)].mean(1)
        # Image-only attainable appearance control, vertical Gaussian
        # sigma=0.25 native cell. Do not conflate this with filtering octants.
        g=np.exp(-.5*(np.arange(-9,10)*2/(.25*T))**2);g/=g.sum()
        low=np.convolve(np.pad(z,9,mode='edge'),g,'valid')
        def span(profile):
            top=np.median(profile[(ys>272)&(ys<295)])
            bottom=np.median(profile[(ys>576)&(ys<615)])
            keep=(ys>=280)&(ys<=607)
            return np.ptp(np.interp(bottom+(top-bottom)*np.array([.1,.9]),np.minimum.accumulate(profile[keep])[::-1],ys[keep][::-1]))
        width.append(span(low)-span(z))
        # Independent strip regression: allow arbitrary intercept and phase;
        # withhold each third P2 row. Raw steps vs slopes and C1 cubic.
        # This does not assume that the old bilinear reader is still active.
        kept=(ys>=296)&(ys<=554);q=ys[kept];target=z[kept]
        train=np.arange(len(q))%3!=0
        winners=[]
        for mode in ('constant','linear','cubic'):
            best=(np.inf,0.,0.)
            for pitch in np.arange(31.,52.,1.):
                for ph in np.arange(0,pitch,2.):
                    u=(q-296-ph)/pitch+3
                    n=np.arange(16);a=abs(u[:,None]-n)
                    if mode=='constant': h=np.eye(16)[np.floor(u+.5).astype(int)]
                    elif mode=='linear': h=np.maximum(1-a,0)
                    else: h=np.where(a<1,1-2.5*a*a+1.5*a**3,np.where(a<2,-.5*a**3+2.5*a*a-4*a+2,0))
                    e=h@np.linalg.lstsq(h[train],target[train],rcond=None)[0]-target
                    best=min(best,(rms(e[~train]),pitch,ph))
            winners.append(best)
        blind.append(winners)
        # 1D cross6 is axial Catmull bounded by the two central values.
        # Refit its linear part to the strip, use its own bounded baseline.
        err,pitch,ph=winners[-1]; u=(ys-296-ph)/pitch+3
        def hcat(v):
            a=abs(v[:,None]-np.arange(16))
            return np.where(a<1,1-2.5*a*a+1.5*a**3,np.where(a<2,-.5*a**3+2.5*a*a-4*a+2,0))
        m=(ys>=280)&(ys<=600)
        P=np.linalg.lstsq(hcat(u[m]),z[m],rcond=None)[0]
        def cb(P):
            i=np.clip(np.floor(u).astype(int),0,len(P)-2)
            return np.clip(hcat(u)@P,np.minimum(P[i],P[i+1]),np.maximum(P[i],P[i+1]))
        # Lift the fitted continuum to native centres. Difference-of-means
        # before/after native cross filter avoids charging resampling as gain.
        v=np.arange(32)/2-.25
        nat=hcat(v)@P
        filt=.75*nat+.125*(np.roll(nat,1)+np.roll(nat,-1))
        changed=z+cb(P+(filt-nat).reshape(-1,2).mean(1))-cb(P)
        d2=lambda k,h:z[k-h]+z[k+h]-2*z[k]
        chord=lambda k:(d2(k,4)-d2(k,12)/9)/2
        # Pick strongest 8/24px high-pass chord in each predicted per-layer
        # interval, +/- one P2 texel for registration. Not a blind pitch fit.
        at=[]
        for y0 in centers:
            dx=(x+10)/T;dy=(720-y0)/T
            dr=T*dy/np.sqrt(256+dx*dx+dy*dy)
            ok=np.flatnonzero((ys>=y0+.30*dr-2)&(ys<=y0+.92*dr+2)&(ys>=305)&(ys<=530))
            if not len(ok):continue
            k=max(ok,key=lambda k:abs(chord(k)));at.append(k)
            allkn.append(chord(k));off.append(chord(k+10))
            def score(v):
                dd=lambda h:v[k+h]+v[k-h]-2*v[k]
                return (dd(4)-dd(12)/9)/2
            effect.append(score(changed))
            control.append(score(low))
            progression.append(np.ptp(z[k:min(k+20,len(z))]))
            diff.append((d2(k,4)/2,(z[k+5]-z[k+2])*T/6,(z[k-2]-z[k-5])*T/6))
            d.line((x-l,ys[k]-t,x+19-l,ys[k]-t),fill='cyan')
        sep.extend(np.diff(ys[at]))
        print('shadow x/y signed h8 highpass',x,[(int(ys[k]),round(float(chord(k)),6)) for k in at])
        smooth.extend([chord(k) for k in np.flatnonzero((ys>=305)&(ys<=530))])
    im.save(D/('opaque-shadow.png' if l==shadow[0] else 'opaque-east-shadow.png'))
    print('shadow guided spacing min/median/max',np.percentile(sep,[0,50,100]),
          'knot/off/all p95',*[round(p95(np.array(a)),7) for a in (allkn,off,smooth)])
    print('shadow raw chord, slope after/before Y/cell, abs slope difference p95',
          *[round(p95(a),6) for a in np.transpose(diff)],round(p95(np.array(diff)[:,1]-np.array(diff)[:,2]),6))
    print('shadow 38px within-interval range median; native cross substitution knee95',round(np.median(progression),6),round(p95(np.array(effect)),7))
    print('shadow appearance-only .25-cell Gaussian: knot p95, median/max |10-90 width change| px',
          round(p95(np.array(control)),7),*np.round(np.percentile(np.abs(width),[50,100]),3))
    print('shadow free fits x: heldout RMSE,pitch,phase vs y296 constant/linear/cubic')
    for x,win in zip(strips,blind):
        print(x,' '.join(f'{r:.6f},{p:.0f},{f:.0f}' for r,p,f in win))

if __name__=='__main__':
    p=argparse.ArgumentParser();p.add_argument('--source');run(p.parse_args().source)
