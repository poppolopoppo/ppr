"""Counterfactual scalar receiver, fit to the visible right-hand band, not a GPU replay."""
import numpy as np
from artifact import image_data, luminance, CELL as S
from angular import jitter, gold, terms, tau, Y0, Ym


def fit_envelope(Y):
    # Search an oblique logistic; linear regression for bright/dark asymptotes.
    # Central held-out lines are never used in this fit. No 41-px comb as input.
    y,x=np.mgrid[253:508:12,973:1268:12]
    value=Y[y-240,x-966]
    best=(float('inf'),)
    for slope in np.arange(.15,.46,.02):
        for width in np.arange(17,51,2):
            for mid in np.arange(306,359,2):
                z=1/(1+np.exp((y-mid-slope*(x-990))/width))
                amp=np.mean((z-z.mean())*(value-value.mean()))/z.var()
                floor=value.mean()-z.mean()*amp
                err=np.mean((floor+amp*z-value)**2)
                if floor>=0 and err<best[0]:
                    best=(err,slope,width,mid,floor,amp)
    err,slope,width,mid,floor,amp=best
    def scene(x,y,native=False):
        edge=mid+slope*(x-990)
        if native:  # a native ray-shadow boundary snapped in columns and height
            xc=990+S*np.floor((x-990)/S+.5)
            edge=mid+S*np.floor(slope*(xc-990)/S+.5)
        return floor+amp/(1+np.exp((y-edge)/width))
    y,x=np.mgrid[265:506:3,981:1258:3]
    mask=((y-253)%12!=0)|((x-973)%12!=0)
    held=scene(x,y)-Y[y-240,x-966]
    print('smooth envelope: slope, width(px), y50 at x990, dark Y, contrast, held-out RMSE',
          *(f'{v:.6f}' for v in (*best[1:],np.mean(held[mask]**2)**.5)))
    return scene


# Coordinates in probe-relative native cells, axes right/down; align coarse y knots
# to one measured slope break. X phase is a nuisance, not inferred from a sidecar.
def scr(u,v):
    return 990+u*S,364+v*S


p=np.arange(-10,15)*2.
U,V=np.meshgrid(p,p)
poles=np.array([jitter(t) for t in range(16)])
centered=poles-poles.mean(axis=0)


def rec(P,x,y,mode):
    X=(x-990)/(2*S)-p[0]/2
    Y=(y-364)/(2*S)-p[0]/2
    ix,iy=np.floor(X).astype(int),np.floor(Y).astype(int)
    fx,fy=X-ix,Y-iy
    if mode=='nearest':
        return P[iy+(fy>=.5),ix+(fx>=.5)]
    def weights(t):
        if mode=='cubic':
            return [-.5*t*(1-t)**2,1-2.5*t*t+1.5*t**3,.5*t+2*t*t-1.5*t**3,-.5*t*t*(1-t)]
        return [1-t,t]
    off=-1 if mode=='cubic' else 0
    v=sum(wx*wy*P[iy+j+off,ix+i+off] for i,wx in enumerate(weights(fx)) for j,wy in enumerate(weights(fy)))
    if mode=='cubic':
        central=[P[iy+j,ix+i] for i in (0,1) for j in (0,1)]
        v=np.clip(v,np.min(central,axis=0),np.max(central,axis=0))
    return v


def fine(scene,t,native,jit):
    du,dv=centered[t%16] if jit else (0.,0.)
    # Bilinear reads of native sector envelope, followed by spatial box average.
    a,b=int(np.floor(du)),int(np.floor(dv))
    fu,fv=du-a,dv-b
    return sum((fu if i else 1-fu)*(fv if j else 1-fv)*scene(*scr(U+k+a+i,V+l+b+j),native)
               for i in (0,1) for j in (0,1) for k in (-.5,.5) for l in (-.5,.5))/4


def proto(scene,t,native,centre=False):
    # Optimistic synchronized far samples; no independent visibility from a near trace.
    # Parent centres at odd offsets from fine centres; half-box 4 around jittered child.
    du,dv=centered[t%16] if centre else poles[t%16]-.5
    u,v=U+du,V+dv
    bx,by=np.floor((u-1)/4),np.floor((v-1)/4)
    fx,fy=(u-1)/4-bx,(v-1)/4-by
    dirs=(np.arange(16)+(t*gold)%1)*tau/16
    dx,dy=np.cos(dirs),np.sin(dirs)
    A=np.zeros(U.shape+(8,)); G=np.zeros_like(A)
    total=np.zeros_like(U); DC=np.zeros_like(U)
    for i in (0,1):
        for j in (0,1):
            pcx,pcy=(bx+i)*4+1,(by+j)*4+1
            w=np.maximum((fx if i else 1-fx)*(fy if j else 1-fy)*tau/16,1e-4)
            ox,oy=(pcx-u)[...,None],(pcy-v)[...,None]
            with np.errstate(divide='ignore',invalid='ignore'):
                h=np.minimum(np.where(abs(dx)>1e-12,(np.sign(dx)*4-ox)/dx,np.inf),
                             np.where(abs(dy)>1e-12,(np.sign(dy)*4-oy)/dy,np.inf))
            B=terms(np.arctan2(oy+dy*h,ox+dx*h))
            # DC-preserving directional source plus m2; smooth at infinity.
            L=(scene(*scr(pcx,pcy),native)[...,None]*(1+.47*np.cos(dirs-.4)+.21*np.sin(2*dirs))).astype('float16').astype(float)
            total+=16*w; DC+=L.sum(-1)*w
            A+=np.einsum('...kb,...k->...b',B,L)*w[...,None]
            G+=B.sum(-2)*w[...,None]
    mean=DC/total
    ac=(A-mean[...,None]*G)*Ym*np.sinc(np.repeat(np.arange(1,5),2)/5)
    return np.concatenate([(mean/Y0)[...,None],ac],axis=-1)


def run():
    scene=fit_envelope(luminance(image_data()[0]))
    y,x=np.mgrid[265:505:3,981:1257:3]
    truth=scene(x,y)
    # Fixed two-cell centres and halfway boundaries. Probe both sides, at subpixel
    # epsilon for an actual jump, and +/-3px for a derivative change at a knot.
    ky,kx=np.meshgrid(364+np.arange(-2,4)*2*S,np.arange(981,1256,6),indexing='ij')
    eps=.001
    print('hypothesis method    mean-error-p95   sparkle-rms  max-y-jump  knot-p95-Y/cell')
    for native in (False,True):
        for method in ('8-direct','8-jitterEMA','16-box-jitterEMA','16-centred-EMA','8-cubic'):
            state=None
            # Score final 16 after warm-up; deterministic rotating golden angle for 16.
            last={}
            for t in range(96):
                if method.startswith('16'):
                    z=proto(scene,t,native,'centred' in method)
                    state=z*0 if state is None else .25*z+.75*state
                    q=2.**(np.clip(np.ceil(np.log2(np.maximum(np.max(abs(state),axis=-1),1e-6)))+15,0,31)-24)
                    state=np.clip(np.floor(state/q[...,None]+.5),0,511)*q[...,None]
                    P=state[...,0]*Y0
                else:
                    jit='jitter' in method
                    z=fine(scene,t,native,jit)
                    a=.75 if jit else 0.
                    P=state=z if state is None else (1-a)*z+a*state
                if t<80: continue
                for mode in (('linear',) if native else ('linear','nearest')):
                    how='cubic' if method=='8-cubic' and mode=='linear' else mode
                    val=rec(P,x,y,how)
                    jj=ky+S
                    jmp=np.max(np.abs(rec(P,kx,jj+eps,how)-rec(P,kx,jj-eps,how)))
                    d2=rec(P,kx,ky-3,how)+rec(P,kx,ky+3,how)-2*rec(P,kx,ky,how)
                    actual=scene(kx,ky-3)+scene(kx,ky+3)-2*scene(kx,ky)
                    last.setdefault(mode,[]).append((val,jmp,np.quantile(abs(d2-actual)*S/3,.95)))
            for mode,history in last.items():
                v=np.array([h[0] for h in history])
                name='native' if native else ('open' if mode=='linear' else 'fallback')
                print(f'{name:9} {method:17}',*(f'{f:.7f}' for f in (
                    np.quantile(abs(v.mean(0)-truth),.95),np.mean((v-v.mean(0))**2)**.5,
                    max(h[1] for h in history),np.mean([h[2] for h in history]))))
    print('native input before probe reconstruction, p95 |error|',np.quantile(abs(scene(x,y,True)-truth),.95))
    for bins in (4,16):
        dirs=(np.arange(bins)+.5)*tau/bins
        factor=(1+.47*np.cos(dirs-.4)+.21*np.sin(2*dirs)).mean()
        print('direct matched-origin angular control',bins,'bins max |DC-truth|',np.max(abs(truth*factor-truth)))
    # Upper bound with same-side native observations available in an open strip:
    # linear along the corridor, no samples through either wall.
    y=np.arange(265,505,1.)
    native_y=364+(np.arange(-8,10)+.5)*S
    exact=scene(990,y); data=scene(990,native_y)
    print('1D same-side native linear fallback at x990 p95 Y error, smooth truth',
          np.quantile(abs(np.interp(y,native_y,data)-exact),.95))
    # Separate downstream mechanism: perfect smooth signal, replicated to P x P
    # display pixels. At P=3 all jumps remain on the presentation grid.
    y,x=np.mgrid[264:504,981:1257]
    for P in (1,3):
        out=scene(P*(x//P)+(P-1)/2,P*(y//P)+(P-1)/2)
        d=np.abs(np.diff(out,axis=0)); b=(y[1:,0]%3==0)
        print('smooth downstream P',P,'p95 on-grid |dY|, fraction ALL differences off-grid nonzero',
              np.quantile(d[b],.95),np.mean(d[~b]>0))


if __name__=='__main__':
    run()
