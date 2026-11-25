"""Native NW replay and eight-face P1 counterfactuals. NumPy + Pillow.
Run from anywhere in the checkout; optional --diag changes the diagnostics root."""
import argparse
from pathlib import Path
import numpy as np
from PIL import Image

D=Path(__file__).resolve().parent
lum=np.array([.2126,.7152,.0722])
j,i=np.indices((9,9))
dist=np.stack([j,i,8-i,8-j],-1)  # distances to S,W,E,N rim; increasing seed ID at ties
side=dist.argmin(-1)
d=dist.min(-1); buried=d>0
names='W SW S SE E NE N NW'.split()
poses=[(876,568),(884,548),(904,540),(924,548),(932,568),(924,588),(904,596),(884,588)]
q95=lambda x:np.quantile(abs(x),.95)
def hdrq(a):
    a=np.maximum(a,0)
    e=np.clip(np.floor(np.log2(np.maximum(a.max(-1),1e-38)/511.5))+25,0,31)
    k=2.**(e[...,None]-24)
    return np.floor(a/k+.5)*k
def parse(path):
    cells=np.zeros((10,10,3)); flags=np.zeros((10,10),int); probes=np.zeros((5,5,3))
    for line in path.read_text().splitlines():
        t=line.split()
        if t[0]=='NW_SEAL_CELL':
            x,y=int(t[1])-880,int(t[2])-584; w=int(t[3],16)
            cells[y,x]=2.**((w>>27)-24)*np.array([(w>>s)&511 for s in (0,9,18)])
            flags[y,x]=int(t[4],16)
        if t[0]=='NW_SEAL_PROBE':
            probes[int(t[2])-292,int(t[1])-440]=np.array([int(h,16) for h in t[3:6]],np.uint16).view(np.float16)
    return cells[:9,:9],flags[:9,:9],probes
def sides(R):
    return np.stack((R[0,i],R[j,0],R[j,8],R[8,i]),axis=2)
def pinned(V,R):
    return np.where(buried[...,None],V,R)
def avg4(V):
    return (np.roll(V,1,0)+np.roll(V,-1,0)+np.roll(V,1,1)+np.roll(V,-1,1))*.25
def relax(R,n,seed=None,w=1,Q=True):
    V=pinned(np.zeros_like(R) if seed is None else seed,R)
    for _ in range(n):
        V=pinned(V+w*(avg4(V)-V),R)
        if Q: V=hdrq(V)
    return V
def nearest(R):
    return pinned(np.take_along_axis(sides(R),side[:,:,None,None],axis=2)[:,:,0],R)
def box(V):
    return V[:8,:8].reshape(4,2,4,2,-1).mean((1,3))
Y0=.3989422804014327
def publish(V):
    return hdrq(box(V)/Y0)*Y0
def band(R,width,fall=0):
    # In a square these are four connected axial open-side candidates.
    # C1 compact weight on gap in face distances, normalized at 3/4-way ties.
    t=np.clip(1-(dist-d[...,None])/width,0,1)
    w=t*t*(3-2*t); w/=w.sum(-1,keepdims=True)
    g=np.maximum(1-fall*dist,.8)
    return pinned((sides(R)*(w*g)[...,None]).sum(2),R)
def anchor(R,V,source=None):
    a=(R[[0,-1],1:-1] if source is None else source[1:-1,1:-1])@lum;b=V[1:-1,1:-1]@lum
    ma=a.mean(0);mb=b.mean(0)
    target=ma+(b-mb)*(a.std(0)/np.maximum(b.std(0),1e-8)).clip(0,4)
    lo=a.min(0);hi=a.max(0)
    out=V.copy();out[1:-1,1:-1]*=(target.clip(lo,hi)/np.maximum(b,1e-8))[...,None]
    return out
def models(R,Q=True,room=None):
    z=nearest(R);c={'nearest':z}
    for n in (1,2,3,4,6,8,12,24,96):
        c[f'zero{n}']=relax(R,n,Q=Q)
    for n,w in ((1,.25),(1,1),(2,.5),(3,1),(4,.5),(4,1),(5,1),(6,1),(12,1)):
        c[f'seed{n}w{w:g}']=relax(R,n,z,w,Q)
    c['zero12w.5']=relax(R,12,w=.5,Q=Q)
    for w in (1,2,3,4,6):
        c[f'band{w}']=band(R,w)
    for flat,outer in ((1,2),(2,3)):
        t=np.clip((outer-(dist-d[...,None]))/(outer-flat),0,1)
        w=t*t*(3-2*t);w/=w.sum(-1,keepdims=True)
        b=(sides(R)*w[...,None]).sum(2)
        c[f'medial{flat}-{outer}']=pinned(b,R)
    for start,end in ((0,2),(1,3)):
        t=np.clip((end-(dist-d[...,None]))/(end-start),0,1)
        a=t*t*(3-2*t)
        v=z[:,:,None]+a[...,None]*(sides(R)-z[:,:,None])
        for sign,lab in ((1,'bright'),(-1,'dark')):
            which=(sign*(v@lum)).argmax(-1)
            c[f'{lab}{start}-{end}']=pinned(np.take_along_axis(v,which[...,None,None],axis=2)[:,:,0],R)
    c['CHfall']=band(R,2,.005)
    # Adversarial control: equilibrate only high-contrast old switch edges.
    # Checks if median-only reporting simply rewards displacing the step.
    for cut in (.02,):
        V=z.copy();edges=[]
        for axis in range(2):
            for s in (-1,1):
                shift=lambda a:np.roll(a,s,axis)
                m=buried&shift(buried)&(side!=shift(side))&(abs((z-shift(z))@lum)>cut)
                edges.append((axis,s,m[...,None]))
        for _ in range(12):
            V=(2*V+sum(m*np.roll(V,s,axis) for axis,s,m in edges))/(2+sum(m.astype(float) for _,_,m in edges))
        c[f'cutOnly{cut:g}']=V
    # A finite optical skin is a distinct falloff from attenuating all depths
    # slightly: only the side-local *excess* above ambient penetrates.
    ambient=np.quantile(R[~buried],.15,axis=0)
    for start,end in ((0,2),(0,3),(1,2),(1,3),(1,4),(2,4)):
        a=np.clip((end-d)/(end-start),0,1);a*=a*(3-2*a)
        c[f'skin{start}-{end}']=pinned(ambient+(band(R,2)-ambient)*a[...,None],R)
    c['anchorCol']=anchor(R,c['zero12'],z)
    c['anchorPinned']=anchor(R,c['zero12'])
    # A seed-independent front irradiance estimate from room-facing rim
    # observations: a least-squares plane. This is a proxy, not open-space CH.
    A=np.stack([np.ones_like(i),(i-4)/4,(j-4)/4],-1)
    plane=A@np.linalg.lstsq(A[~buried],R[~buried],rcond=None)[0]
    c['frontPlane']=pinned(np.clip(plane,R[~buried].min(0),R[~buried].max(0)),R)
    # Chord continuation: transport opposite edge means (same component)
    # across the entire face, along the stronger of the two axes.
    borders=np.array([edge[1:-1].mean(0) for edge in (R[0],R[:,0],R[:,-1],R[-1])])
    ax=abs((borders[2]-borders[1])@lum)>abs((borders[3]-borders[0])@lum)
    t=(i if ax else j)/8;lo,hi=borders[[1,2] if ax else [0,3]]
    for spread in (3,5,8):
        h=np.clip((t-.5)*8/spread+.5,0,1)
        a=h*h*(3-2*h)
        c[f'frontChord{spread}']=pinned(lo+(hi-lo)*a[...,None],R)
    # Isolate a nearest-room DC-only hypothesis: same face unless laterally
    # blended. No actual open CH in the dump; the directional term is unknown.
    c['frontMean']=pinned(np.broadcast_to(R[~buried].mean(0),R.shape),R)
    if room is not None:
        # room[j,i,s] is open-side angular mean (no lateral normal); projected
        # flat-face response minus that mean is the measured signed lobe proxy.
        w=np.clip(1-(dist-d[...,None])/2,0,1); w=w*w*(3-2*w); w/=w.sum(-1,keepdims=True)
        c['roomNearest']=pinned(np.take_along_axis(room,side[:,:,None,None],axis=2)[:,:,0],R)
        c['roomBand2']=pinned((w[...,None]*room).sum(2),R)
        c['lobeHalf2']=pinned((w[...,None]*np.maximum(0,room+(sides(R)-room)*2.**(-dist[...,None]/2))).sum(2),R)
        B=np.stack([room[0,:,0],room[:,0,1],room[:,0,2],room[0,:,3]])
        P=np.stack([A[0],A[:,0],A[:,-1],A[-1]])
        c['roomFrontPlane']=pinned(np.clip(A@np.linalg.lstsq(P.reshape(-1,3),B.reshape(-1,3),rcond=None)[0],
                                           B.min((0,1)),B.max((0,1))),R)
    return {k:hdrq(v) if Q else v for k,v in c.items()}

def steps(V):
    y=V@lum; sw=[];same=[];edge=[]
    for p in range(1,8):
        for q in range(1,8):
            for r,s in ((p+1,q),(p,q+1)):
                if max(r,s)<8:
                    (same if side[p,q]==side[r,s] else sw).append(abs(y[p,q]-y[r,s]))
    for axis in (0,1):
        edge.extend(abs(np.diff(y,axis=axis)).ravel())
    return [np.median(sw),np.median(same),abs(y[3,3]-y[4,3]),max(sw),np.quantile(edge,.95)]

# Forward / inverse of the monotone part of display_agx.slang; clipped values
# are observations at a bound, not uniquely invertible.
M=np.array([[.412456,.212673,.0193339],[.357576,.715152,.119192],[.180438,.072175,.950304]])@np.array(
    [[1.7166634,-.6666738,.0176425],[-.3556733,1.6164557,-.042777],[-.2533681,.0157683,.9422433]])@np.array(
    [[.85662715,.13731897,.11189821],[.09512124,.76124199,.07679942],[.04825161,.10143904,.81130237]])
O=np.array([[1.12710058,-.14132976,-.14132976],[-.11060664,1.1578237,-.11060664],[-.01649394,-.01649394,1.2519364]])
N=np.array([[.636953,.2626983,0],[.1446169,.6780088,.0280731],[.1688558,.0592929,1.0608272]])@np.array(
    [[3.2404542,-.969266,.0556434],[-1.5371385,1.8760108,-.2040259],[-.4985314,.041556,1.0572252]])
tab=np.linspace(.09,.99,12001)
def sig(x):
    return np.polyval([-17.86,78.01,-126.7,92.06,-28.72,4.361,-.1718,.002857],x)
def forward(scene):
    v=sig(np.clip((np.log2(np.maximum(np.maximum(scene,0)@M,1e-10))+12.47393)/16.499999,0,1))
    p=1.4*np.maximum(v,0)**1.35-.4*(v@lum)[...,None]
    return np.clip(np.maximum(p@O,0)**2.2@N,0,1)
def inverse(rgb):
    p=np.maximum(rgb@np.linalg.inv(N),0)**(1/2.2)@np.linalg.inv(O)
    l=np.maximum(p@lum,.02)
    for _ in range(14):
        v=(np.maximum(p+.4*l[...,None],0)/1.4)**(1/1.35);l=v@lum
    return np.maximum(2.**(np.interp(v,sig(tab),tab)*16.499999-12.47393)@np.linalg.inv(M),0)
def hats(z,n):
    return np.maximum(1-abs(z[:,None]-n)/2,0)
def proj(K,x,y,n):
    return np.einsum('ai,ijc,bj->abc',hats(y,n),K,hats(x,n),optimize=True)
L=np.arange(-1,11,2);dense=L[1:5]
def pixels(path):
    z=np.asarray(Image.open(path).convert('RGB'))/255
    return np.where(z<.04045,z/12.92,((z+.055)/1.055)**2.4)
def roi(rgb,c):
    s=120/11.756;cx,cy=c
    x=3*283.363+(np.arange(1280)+.5)/s-cx+4
    y=3*178.386+(719.5-np.arange(720))/s-cy+4
    a=(x>-.2)&(x<9.2); b=(y>-.2)&(y<9.2)
    return rgb[np.ix_(b,a)],x[a],y[b]
def knots(a,x,y):
    sel=(x>.4)&(x<8.6); t=(y>.4)&(y<8.6)
    B=np.linalg.pinv(hats(y[t],L));C=np.linalg.pinv(hats(x[sel],L))
    return np.einsum('ia,abc,jb->ijc',B,a[np.ix_(t,sel)],C,optimize=True)
def metrics(Y,x,y):
    a=[]
    for A,u,v in ((Y,x,y),(Y.T,y,x)):
        q=v[4:-4,None]
        d2=(A[8:]+A[:-8]-2*A[4:-4])*.5
        ok=(q>1+4/(120/11.756))&(q<7-4/(120/11.756))&((u>1)&(u<7))
        a.append((d2[ok&(abs(q%2-1)<1.1/(120/11.756))],d2[ok],
                  d2[ok&(abs(q%1-.5)<1.1/(120/11.756))]))
    return [np.concatenate(v) for v in zip(*a)],np.ptp(np.percentile(Y[np.ix_((y>1)&(y<7),(x>1)&(x<7))],[5,95]))
def boundaries(K0,K12,prior,use_after=True):
    # Linear native forward model from 32 rim samples to 16 pure probes.
    B=np.zeros((9,9,32));B[~buried]=np.eye(32)
    A=box(nearest(B)).reshape(16,32);H=box(relax(B,12,Q=False)).reshape(16,32)
    Z=[A];Y=[K0.reshape(16,3)]
    if use_after:Z.append(H);Y.append(K12.reshape(16,3))
    # Second-difference penalty along each face, no tangential coupling at corners.
    smooth=np.concatenate([np.diff(v,2,axis=0) for v in (B[0],B[-1],B[:,0],B[:,-1])])
    Z.extend([.035*smooth,.015*np.eye(32)]);Y.extend([np.zeros((28,3)),.015*prior[~buried]])
    R=np.zeros((9,9,3));R[~buried]=np.maximum(0,np.linalg.lstsq(np.vstack(Z),np.vstack(Y),rcond=None)[0])
    return R

def outside(rgb,c):
    # The absolute background intensity is NOT a native probe. Calibrate its
    # scale against the mixed-probe open DC below and report the misfit.
    u=np.arange(.5,9);x0=c[0]-4;y0=c[1]-4;s=120/11.756
    def get(x,y):
        px=np.floor((x0+x-3*283.363)*s).astype(int);py=np.floor(720-(y0+y-3*178.386)*s).astype(int)
        return inverse(rgb[py,px])
    return np.stack([get(u,-.5)[i],get(-.5,u)[j],get(9.5,u)[j],get(u,9.5)[i]],axis=2)

def mixed_open(old,G):
    east=(4*G[:4,4]*.3989422804-old[:8,8].reshape(4,2,3).sum(1))/2
    north=(4*G[4,:4]*.3989422804-old[8,:8].reshape(4,2,3).sum(1))/2
    return np.stack((east,north))

def near_control(root):
    A,B=(pixels(root/p/'after-near/frozen.png')@lum for p in ('hrc-sector-filter','hrc-native-fill'))
    S=120/5.838
    for label,strips in [('gap',range(172,605,48)),('east',range(700,893,48))]:
        values=[]
        for x in strips:
            profiles=np.stack([a[:,x:x+20].mean(1) for a in (A,B)])
            def knee(k):
                dd=lambda h: profiles[:,k+h]+profiles[:,k-h]-2*profiles[:,k]
                return (dd(8)-dd(24)/9)/2
            for world in (113,111,109,107,105):
                y0=720+(31.260*3-world)*S;dx=(x+10)/S;dy=(720-y0)/S
                dr=S*dy/np.sqrt(256+dx*dx+dy*dy)
                ks=np.flatnonzero((np.arange(720)+.5>=y0+.3*dr-2)&(np.arange(720)+.5<=y0+.92*dr+2))
                k=ks[np.argmax(abs(knee(ks)[0]))]
                values.append(knee(k))
        print('actual near fixed-site h8 knee before,12 sweeps',label,*[f'{q95(a):.7f}' for a in np.array(values).T])

def search_native(R):
    stats=[];faces=sides(R);gap=dist-d[...,None]
    for flat in np.arange(0,3.01,.25):
        for span in np.arange(.25,4.01,.25):
            t=np.clip((flat+span-gap)/span,0,1);w=t*t*(3-2*t);w/=w.sum(-1,keepdims=True)
            for decay in (0,.005,.02):
                V=pinned((faces*(w*np.maximum(1-decay*dist,.8))[...,None]).sum(2),R)
                stats.append(steps(hdrq(V))[:2])
    a=np.asarray(stats);s=a[:,0]<=.005;g=a[:,1]<=.0014
    print('medial sweep: total, pass-switch, pass-same, pass-both, min same | switch passes',
          len(a),sum(s),sum(g),sum(s&g),round(a[s,1].min(),7))

def main(root):
    n=root/'hrc-native-fill';old,F,G=parse(root/'hrc-opaque-native/nw-seal-native-and-ch.txt')
    after,F1,G1=parse(n/'nw-seal-native.txt')
    before=pixels(root/'hrc-sector-filter/after-far/frozen.png')
    observed=pixels(n/'after-far/frozen.png')
    room=outside(before,poses[-1])
    obs=mixed_open(old,G)
    bg=np.stack((room[:8,0,2].reshape(4,2,3).mean(1),room[0,:8,3].reshape(4,2,3).mean(1)))
    scale=np.median(obs/np.maximum(bg,1e-8),axis=(0,1))
    print('NW mixed open-only mean E,N by 2-cell interval (Y)',obs@lum)
    print('background -> room RGB gain',scale,'E,N relative Y RMSE',np.sqrt(np.mean(((bg*scale-obs)@lum)**2,axis=1))/np.mean(obs@lum,axis=1))
    def room_side(name,pose):
        a=outside(before,pose)*scale
        if name=='NW':
            # Measured means of each pair of open cells; interpolate about
            # their centres, endpoint hold at the final single corner cell.
            for axis,side_id in enumerate((2,3)):
                z=np.stack([np.interp(np.arange(9),np.arange(4)*2+.5,obs[axis,:,ch]) for ch in range(3)],axis=1)
                a[:,:,side_id]=z[j if axis==0 else i]
        return a
    sim=models(old,room=room_side('NW',poses[-1]))
    assert np.array_equal(F,F1) and np.array_equal(old[~buried],after[~buried])
    assert np.array_equal(sim['zero12'],after) and np.array_equal(sim['nearest'],old)
    assert np.array_equal(hdrq(box(old)/Y0),G[:4,:4])
    print('NW replay: 81/81 native RGB triplets exact incl 32 rim values.')
    print('pinned ends of NW column x=883:',old[[0,8],3]@lum)
    search_native(old)
    print('NW native: model     median sw, same, example, max switch, p95 all adjacent')
    for k,V in sim.items():print(k,*[f'{v:.6f}' for v in steps(V)])
    f,x,y=roi(before,poses[-1]); mask=(x>1)&(x<7)&((y>1)&(y<7))[:,None]
    rad=proj(G[:4,:4]*.3989422804,x,y,dense)
    gain=np.median((inverse(f)/np.maximum(rad,1e-6))[mask],axis=0)
    print('NW seal inferred linear material gain RGB:',gain)
    pooled={}; contrasts={}; checked=[];other_anchor={};altern=[];montage=[]
    for name,pose in zip(names,poses):
        f,x,y=roi(before,pose);g=roi(observed,pose)[0]
        sc=inverse(f);sc2=inverse(g)
        k0=knots(sc,x,y)[1:5,1:5]/gain;k12=knots(sc2,x,y)[1:5,1:5]/gain
        # Priors from perimeter pixels only; use true readback on NW to cross-check.
        xi=[np.argmin(abs(x-t)) for t in np.arange(.5,9)]
        yi=[np.argmin(abs(y-t)) for t in np.arange(.5,9)]
        prior=sc[np.ix_(yi,xi)]/gain
        Rc=boundaries(k0,k12,prior,False)
        R=boundaries(k0,k12,prior) if name!='NW' else old
        seed=nearest(R);bm=publish(hdrq(seed))
        def prediction(V):
            delta=proj(publish(V)-bm,x,y,dense)*gain
            return ((f+forward(sc+delta)-forward(sc)).clip(0,1))@lum
        mask=(x>1)&(x<7)&((y>1)&(y<7))[:,None]
        chk=proj(publish(relax(Rc,12))-publish(hdrq(nearest(Rc))),x,y,dense)*gain
        ga=metrics(g@lum,x,y);baseline=metrics(f@lum,x,y)
        def check(Y):
            m=metrics(Y,x,y)
            return [np.sqrt(np.mean(((Y-g@lum)[mask])**2)),m[1]/baseline[1],q95(m[0][0])]
        checked.append((name,check((f+forward(sc+chk)-forward(sc)).clip(0,1)@lum),check(prediction(relax(R,12))),
                        ga[1]/baseline[1],q95(ga[0][0])))
        vv=models(R,room=room_side(name,pose));r12=publish(vv['zero12'])
        for k,V in vv.items():
            score=metrics(prediction(V),x,y)
            pooled.setdefault(k,[]).append(score[0])
            contrasts.setdefault(k,[]).append(score[1]/baseline[1])
            if k in ('band2','medial1-2','seed3w1','cutOnly0.02'):
                # Propagate changes back from the measured candidate in place
                # of forward from baseline; sensitivity, not a confidence bound.
                dy=proj(publish(V)-r12,x,y,dense)*gain
                sm=metrics((g+forward(sc2+dy)-forward(sc2)).clip(0,1)@lum,x,y)
                other_anchor.setdefault(k,[]).append((sm[0],sm[1]/baseline[1]))
        # A fixed publication, two readers. Outside the scored 1..7 core
        # these inferred knots include nuisance mixed/edge terms.
        from p1_readers import read
        gx,gy=np.meshgrid((x+1)/2,(y+1)/2)
        K=knots(sc,x,y)
        V=vv['medial1-2'];K[1:5,1:5]+=(publish(V)-bm)*gain
        cubic=np.stack([read(K[:,:,c],gx,gy,'cubic') for c in range(3)],axis=2)
        linear=proj(K,x,y,L)
        base_scene=sc+proj(publish(V)-bm,x,y,dense)*gain
        changed=(f+forward(base_scene+cubic-linear)-forward(sc)).clip(0,1)
        sm=metrics(changed@lum,x,y);altern.append((sm[0],sm[1]/baseline[1]))
        # Registered interior only; apply colour transform to model deltas,
        # retain original capture outside valid interpolation support.
        trial=(f+forward(base_scene)-forward(sc)).clip(0,1)
        montage.append([f,g,np.where(mask[...,None],trial,f)])
    print('candidate validation: baseline-only inverse vs paired inverse (NW true inputs): RMSE,Y contrast,knee; actual contrast,knee')
    for name,a,b,c,k in checked:print(name,*[f'{v:.5f}' for v in (*a,*b,c,k)])
    print('predicted capture: pooled probe/all/native p95; contrast % W SW S SE E NE N NW')
    for k,ls in pooled.items():
        print(k,*[f'{q95(np.concatenate(g)):.6f}' for g in zip(*ls)],
              *[f'{100*t:.1f}' for t in contrasts[k]])
    for k,ls in list(other_anchor.items())+[('medial1-2 cubic (baseline anchored)',altern)]:
        vals,ret=zip(*ls)
        print('sensitivity',k,*[f'{q95(np.concatenate(v)):.6f}' for v in zip(*vals)],
              f'{100*min(ret):.2f}..{100*max(ret):.2f}%')
    from PIL import ImageDraw
    panel=Image.new('RGB',(8*98,3*118));draw=ImageDraw.Draw(panel)
    for col,images in enumerate(montage):
        for row,pic in enumerate(images):
            a=np.where(pic<=.0031308,pic*12.92,1.055*pic**(1/2.4)-.055)
            panel.paste(Image.fromarray(np.uint8(np.round(np.clip(a,0,1)*255))),(col*98,row*118+18))
            draw.text((col*98+2,row*118+1),names[col]+' '+['old','GPU 12','band model'][row],fill='white')
    panel.save(D/'buried-comparison.png')
    near_control(root)

if __name__=='__main__':
    p=argparse.ArgumentParser();p.add_argument('--diag',type=Path,default=D.parents[3]/'out/diagnostics')
    main(p.parse_args().diag)
