"""P1 crop, blind line detection, latent lattice fit, reader substitution and smooth oracles."""
from pathlib import Path
import hashlib
import sys
import numpy as np
from PIL import Image, ImageDraw
from artifact import luminance
import spatial

D=Path(__file__).resolve().parent
ROI=(360,185,690,515)
S=720/(2*7.880)*.333333
modes=('linear','hermite','cubic','cross5','vertical3','cross6')
q95=lambda v: np.quantile(abs(v),.95)


def weights(t):
    a=-.5*t*(1-t)**2
    b=-.5*t*t*(1-t)
    return [a,1-t-2*a+b,t+a-2*b,b]


def read(P,x,y,mode):
    i,j=np.floor(x).astype(int),np.floor(y).astype(int)
    u,v=x-i,y-j
    def tap(k,l):
        return P[(j+l)%P.shape[0],(i+k)%P.shape[1]]
    def bil(u,v,k=0,l=0):
        return ((1-v)*((1-u)*tap(k,l)+u*tap(k+1,l))+
                v*((1-u)*tap(k,l+1)+u*tap(k+1,l+1)))
    if mode=='linear': return bil(u,v)
    if mode=='hermite': return bil(u*u*(3-2*u),v*v*(3-2*v))
    wx,wy=weights(u),weights(v)
    if mode=='cubic':
        val=sum(a*b*tap(k-1,l-1) for k,a in enumerate(wx) for l,b in enumerate(wy))
        four=[tap(k,l) for k in (0,1) for l in (0,1)]
        return np.clip(val,np.minimum.reduce(four),np.maximum.reduce(four))
    if mode=='vertical3':
        return sum(b*((1-u)*tap(0,l-1)+u*tap(1,l-1)) for l,b in enumerate(wy))
    # 5 filtered samples, not 5 point reads: combine positive central weights;
    # omit only the product of x- and y-corrections. Exact cubic on axial fields.
    U,V=wx[2]/(wx[1]+wx[2]),wy[2]/(wy[1]+wy[2])
    t=[bil(U,V),bil(0,V,-1),bil(0,V,2),bil(U,0,0,-1),bil(U,0,0,2)]
    z=(1-wx[0]-wx[3]-wy[0]-wy[3])*t[0]+wx[0]*t[1]+wx[3]*t[2]+wy[0]*t[3]+wy[3]*t[4]
    central=[tap(k,l) for k in (0,1) for l in (0,1)]
    if mode=='cross6':  # scalar case of clipping RGB luminance to 4 central half-alpha values
        central=[c.astype('float16').astype(float) for c in central]
        return np.clip(z,np.maximum(0,np.minimum.reduce(central)*.9995-3e-8),np.maximum.reduce(central)*1.0005+3e-8)
    return np.clip(z,np.minimum.reduce(central),np.maximum.reduce(central))


def hats(n,period,phase,at):
    z=at/period+phase
    k=np.floor(z).astype(int)
    h=np.zeros((len(at),int(np.ceil(n/period))+3))
    h[np.arange(len(at)),k]=1-(z-k)
    h[np.arange(len(at)),k+1]=z-k
    return h


def axis_fit(Y):
    pos=np.arange(1,len(Y),4)
    data=Y[pos,::5]
    best=(np.inf,0,0)
    for p in np.arange(27.,34.01,.25):
        for ph in np.arange(0,1,.04):
            h=hats(len(Y),p,ph,pos)
            rms=np.mean((h@np.linalg.lstsq(h,data,rcond=None)[0]-data)**2)
            best=min(best,(rms,p,ph))
    return best[1:]


def lattice(Y):
    px,fx=axis_fit(Y.T); py,fy=axis_fit(Y)
    y=np.arange(Y.shape[0]);x=np.arange(Y.shape[1])
    hx=hats(len(x),px,fx,x);hy=hats(len(y),py,fy,y)
    # Use one in nine pixels for the fit; remaining pixels are not node data.
    P=np.linalg.pinv(hy[::3])@Y[::3,::3]@np.linalg.pinv(hx[::3]).T
    gx,gy=np.meshgrid(x/px+fx,y/py+fy)
    z=read(P,gx,gy,'linear')
    yy,xx=np.indices(Y.shape)
    hold=((xx%3!=0)|(yy%3!=0))&(xx>38)&(yy>38)&(xx<len(x)-38)&(yy<len(y)-38)
    print('latent lattice periods x/y, offset fractions, held-out Y RMSE',px,py,fx,fy,np.mean((Y-z)[hold]**2)**.5)
    return P,gx,gy,px,py,fx,fy


def fit(Y):
    y,x=np.mgrid[18:310:6,12:323:6]
    data=Y[y,x]
    # Width increases with distance from the left pillar. Coordinate search on
    # three refining grids; asymptotes use linear least squares for each trial.
    best=(np.inf,(100,.32,18,.08),0,0)
    for steps in [(6,.06,4,.025),(2,.02,1,.008),(.7,.006,.3,.002)]:
        start=np.array(best[1])
        for d in np.ndindex(7,7,7,7):
            mid,s,w,dw=params=start+(np.array(d)-3)*steps
            width=w+dw*x
            if width.min()<2: continue
            z=1/(1+np.exp(np.clip((y-mid-s*x)/width,-80,80)))
            amp=np.mean((data-data.mean())*(z-z.mean()))/z.var()
            lo=data.mean()-amp*z.mean()
            err=np.mean((data-lo-amp*z)**2)
            if err<best[0] and lo>=0: best=(err,params,lo,amp)
    err,(mid,s,w,dw),lo,amp=best
    def scene(x,y):
        return lo+amp/(1+np.exp(np.clip((y-mid-s*x)/np.maximum(3,w+dw*x),-80,80)))
    print('logistic mid,slope,width,dwidth/dx,floor,amplitude,fit RMSE',mid,s,w,dw,lo,amp,err**.5)
    return scene


def peaks(Y,left,right):
    z=Y[:,left:right].mean(1); tt=np.arange(3,11)
    cand=[]
    for y in range(48,221):
        l=np.polyfit(-tt,z[y-tt],1);r=np.polyfit(tt,z[y+tt],1)
        cand.append((abs(r[0]-l[0]),y,l[0],r[0],r[1]-l[1],(z[y-6]+z[y+6])/2-z[y]))
    picks=[]
    for c in sorted(cand,reverse=True):
        if c[0]>.00015 and all(abs(c[1]-p[1])>13 for p in picks): picks.append(c)
    return sorted(picks,key=lambda c:c[1])


def knee(Y,left,right,k,span=3):
    # High-pass second differences: zero on any quadratic. Removes much of the
    # physical curvature, but is not ground truth. Average along x before scoring.
    z=Y[:,left:right].mean(1)
    def d2(h):
        return z[k-h]+z[k+h]-2*z[k]
    return (d2(span)-d2(3*span)/9)/2


def run():
    if len(sys.argv)>1:
        source=Path(sys.argv[1])
        assert hashlib.sha256(source.read_bytes()).hexdigest()=='cade8cee2e9652bdc806c44e52b906d51b346e012a395b44c50cad18fe1986d7'
        Image.open(source).convert('RGB').crop(ROI).save(D/'p1-gap.png')
    Y=luminance(np.asarray(Image.open(D/'p1-gap.png')))
    print('native px/probe px',S,2*S)
    print('unshifted y probe centres and containing edges (pose), within ROI')
    base=719.5+26.986/.333333*S  # sidecar is camera origin at lower left
    for offset in (-S,0):
        seq=base+offset+np.arange(-75,-25)*2*S
        print(np.round(seq[(seq>=230)&(seq<=400)],2))
    print('world x at ROI bounds and projected shell edges x126,128,152,154/top y112',
          [round(35.087/.333333+(x+.5)/S,2) for x in (360,690)],
          [round((i-35.087/.333333)*S-.5,2) for i in (126,128,152,154)],
          round(base-112*S,2))
    print('six odd-cell knot predictions with layer offset at x436 (factors .08 to .70)')
    for cy in range(113,102,-2):
        edges=[]
        for factor in (.08,.70):
            y0=base-cy*S
            for _ in range(5):
                dx=(436+.5)/S;dy=(719.5-y0)/S
                y0=base-cy*S+S*(1-factor)*dy/np.sqrt(256+dx*dx+dy*dy)
            edges.append(y0)
        print(cy,*np.round(sorted(edges),2))
    samples=[]
    print('blind peaks: x0 x1 | y | slopes above/below Y/cell | intercept gap | 6px chord')
    for left in (32,64,96,128,160,192,224):
        for _,y,l,r,j,c in peaks(Y,left,left+24):
            print(360+left,384+left,185+y,*(f'{v:.7f}' for v in [l*S,r*S,j,c]))
            if 45<=left and 46<=y<=220: samples.append((left,y))
    P,gx,gy,px,py,fx,fy=lattice(Y)
    # Give a piecewise constant y model its own best phase and row levels.
    # Compare on withheld rows in the same strips; linear is also refit in 1D.
    for left in (32,64,128,224):
        k=np.arange(48,221); val=Y[k,left:left+24].mean(1)
        train=k%3==0; errors=[]
        for constant in (True,False):
            best=(np.inf,0,0.)
            for p in np.arange(27,34.1,.5):
                for ph in np.arange(0,1,.025):
                    H=hats(len(Y),p,ph,k)
                    if constant: H=np.eye(H.shape[1])[np.argmax(H,axis=1)]
                    err=H@np.linalg.lstsq(H[train],val[train],rcond=None)[0]-val
                    score=np.mean(err[train]**2)
                    if score<best[0]: best=(score,p,np.mean(err[~train]**2)**.5)
            errors.append(best[1:])
        print('strip x, independent best pitch/heldout RMSE: constant vs linear',360+left,*np.round(errors,6))
    scene=fit(Y)
    y,x=np.indices(Y.shape); mask=(x>=64)&(x<=260)&(y>=48)&(y<=220)
    ip,jp=np.meshgrid(np.arange(P.shape[1]),np.arange(P.shape[0]))
    # Oracle samples use exactly the physical pitch; choose fitted grid phase.
    fix=(ip-fx)*2*S; fiy=(jp-fy)*2*S
    Q=sum(scene(fix+a*S,fiy+b*S) for a in (-.5,.5) for b in (-.5,.5))/4
    raw=read(P,gx,gy,'linear')
    old=np.array([knee(Y,l,l+24,k) for l,k in samples])
    print('photo score sites, p95 absolute high-pass chord Y',len(old),q95(old))
    print('reader    photo+delta p95knee  reduction%   recalibrated fit p95error  smooth-fixture p95error')
    panel=Image.new('RGB',(3*Y.shape[1],Y.shape[0]+24),'#1b1d24')
    rgb=np.asarray(Image.open(D/'p1-gap.png'))/255
    lin=np.where(rgb<=.04045,rgb/12.92,((rgb+.055)/1.055)**2.4)
    for m in modes:
        changed=Y+read(P,gx,gy,m)-raw
        v=np.array([knee(changed,l,l+24,k) for l,k in samples])
        fitted=read(Q,x/(2*S)+fx,y/(2*S)+fy,m)
        smooth=read(spatial.probe(0,0,True),(spatial.x-1)/2,(spatial.y-1)/2,m)
        print(m,*(f'{z:.7f}' for z in [q95(v),100*(1-q95(v)/q95(old)),
                                          q95((fitted-scene(x,y))[mask]),q95(smooth-spatial.scene(spatial.x,spatial.y))]))
        if m in ('linear','hermite','cross6'):
            idx=('linear','hermite','cross6').index(m)
            L=np.maximum(0,lin*np.maximum(changed,0)[:,:,None]/np.maximum(Y[:,:,None],1e-10))
            Srgb=np.where(L<=.0031308,12.92*L,1.055*L**(1/2.4)-.055)
            # Outer cells lack a recovered neighbouring stencil: show only original there.
            out=np.round(255*np.clip(Srgb,0,1)).astype('u1')
            out[~mask]=np.round(255*rgb[~mask]).astype('u1')
            panel.paste(Image.fromarray(out),(idx*Y.shape[1],24))
            ImageDraw.Draw(panel).text((idx*Y.shape[1]+5,4),['Original P1','Hermite substitution','Six-tap substitution'][idx],fill='white')
    panel.save(D/'p1-comparison.png')
    print('sensitivity to chord half-span in pixels; p95 photo+delta Y at fixed sites')
    print('span',*modes)
    for h in (2,3,4,5,6,7):
        row=[]
        for m in modes:
            changed=Y+read(P,gx,gy,m)-raw
            row.append(q95(np.array([knee(changed,l,l+24,k,h) for l,k in samples])))
        print(h,*(f'{v:.7f}' for v in row))
    # All interior y (unselected) and half a period past each blind detection.
    for label,sites in [('half-period',[(l,k+15) for l,k in samples]),
                        ('all rows',[(l,k) for l in range(64,225,32) for k in range(48,221)])]:
        print('6px chord p95',label,end=' ')
        for m in modes:
            changed=Y+read(P,gx,gy,m)-raw
            print(f'{q95(np.array([knee(changed,l,l+24,k,6) for l,k in sites])):.7f}',end=' ')
        print()
    return Y,P,gx,gy,samples


if __name__=='__main__': run()
