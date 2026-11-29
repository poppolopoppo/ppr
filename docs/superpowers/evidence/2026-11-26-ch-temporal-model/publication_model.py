"""Publication-only controls. Each input is fresh; no inferred rays from screenshots."""
import numpy as np
from pathlib import Path

from angular import basis, fit, light, m, rgb9, tau
from spatial import scene


def rms(a):
    return np.mean(a*a)**.5


def offsets():
    # Centred 16-point Hammersley net, permuted by bit reversal in time.
    i=5*np.arange(16)%16
    r=np.array([int(f"{k:04b}"[::-1],2) for k in i])
    return (np.column_stack([r+.5,i+.5])/16-.5)*4


def read(field, x, y, origin, pitch):
    gx,gy=(x-origin[0])/pitch,(y-origin[1])/pitch
    ix,iy=np.floor(gx).astype(int),np.floor(gy).astype(int)
    u,v=gx-ix,gy-iy
    return sum(field[(iy+j)%len(field),(ix+i)%len(field)]*(u if i else 1-u)*(v if j else 1-v)
               for i in (0,1) for j in (0,1))


def sample(x,y,width):
    if width=="fold":
        taps=list(zip((-1.5,-.5,.5,1.5),np.array([1,7,7,1])/16))
        return sum(a*b*scene(x+i,y+j) for i,a in taps for j,b in taps)
    d=np.arange(width)-(width-1)/2
    return sum(scene(x+i,y+j) for i in d for j in d)/width**2


def spatial():
    x,y=np.meshgrid(*[np.arange(0,32,.25)+1]*2)
    truth=scene(x,y)
    print("periodic waves; pitch/footprint/history; mean RMS, p95, knot95/cell, temporal RMS")
    for pitch,foot,reference,mode in [
            (2,2,2,"fixed"),(2,"fold",2,"fixed"),(4,4,4,"fixed"),(4,2,4,"gather"),(4,4,4,"gather"),
            (4,4,2,"gather"),(4,2,2,"interlace"),(4,4,2,"interlace")]:
        orig=reference/2
        rx,ry=np.meshgrid(*[np.arange(orig,32,reference)]*2)
        cx,cy=np.meshgrid(*[np.arange(pitch/2,32,pitch)]*2)
        hist=np.zeros_like(rx)
        frames=[]
        for t in range(96):
            if mode=="fixed":
                hist=sample(cx,cy,foot)
            elif mode=="gather":
                dx,dy=offsets()[t%16]
                f=sample(cx+dx,cy+dy,foot)
                fresh=read(f,rx,ry,(pitch/2+dx,pitch/2+dy),pitch)
                hist=fresh if t==0 else .25*hist+.75*fresh
            else:
                # Stable four distinct addresses; no spatial reprojection blur.
                i,j=((0,0),(1,1),(0,1),(1,0))[t%4]
                hist[j::2,i::2]=sample(rx[j::2,i::2],ry[j::2,i::2],foot)
            if t>=80:
                frames.append(read(hist,x,y,(orig,orig),reference))
        avg=np.mean(frames,axis=0)
        err=avg-truth
        knot=[]
        for axis,z in ((0,y),(1,x)):
            d=(np.roll(err,1,axis)+np.roll(err,-1,axis)-2*err)/.25
            knot.extend(d[(z-orig)%reference==0])
        print(pitch,foot,reference,mode,*[f"{v:.6f}" for v in (
            rms(err),np.percentile(abs(err),95),np.percentile(np.abs(knot),95),rms(frames-avg))])
    for f in (1/16,1/8,3/16,1/4):
        gains=[]
        for pitch in (2,4):
            box=np.cos(tau*f*(np.arange(pitch)-(pitch-1)/2)).mean()
            h=box*np.sinc(pitch*f)**2
            # Exact fractional re-grid response before fixed reference interpolation.
            d=offsets()[:,0]/pitch
            u=(-d)%1
            gather=((1-u)*np.exp(-1j*tau*f*pitch*u)+u*np.exp(1j*tau*f*pitch*(1-u))).mean()
            gains.extend([h, h*gather.real])
        print("fundamental f; fixed/regrid pitch2, fixed/regrid pitch4",f,np.round(gains,5))


def ch(values):
    count=len(values)
    centres=(np.arange(count)-.5)*tau/count
    c=fit(centres,values,np.full(count,tau/count),False)
    c[1:]*=np.sinc(m[:,None]/count)
    if count==8:
        c[-2:]=0
    return c


def encode(c, half, bits):
    packed=c.copy()
    packed[0]=c[0].astype(np.float16) if half else rgb9(c[0])
    # Round scale to BF16 nearest even, matching Format C.
    q=2**(bits-1)-1
    word=np.array(abs(c[1:]).max()/q,dtype=np.float32).view(np.uint32).item()
    step=np.array((word+0x7fff+((word>>16)&1))&0xffff0000,dtype=np.uint32).view(np.float32)
    if step:
        packed[1:]=np.clip(np.rint(c[1:]/step),-q,q)*step
    return packed


def angle_tests():
    theta=(np.arange(1440)+.5)*tau/1440
    B=basis(theta)
    data={}
    for phase in (np.arange(16)+.31)*tau/16:
        ref=light(theta,phase)
        for n in (8,16):
            width=tau/n
            centres=(np.arange(n)-.5)*width
            samples=light(centres[:,None]+((np.arange(512)+.5)/512-.5)*width,phase).mean(1)
            c=ch(samples)
            for tag,vals in [
                ("CH float",B@c),
                ("CH C",B@encode(c,False,8)),("CH trueHalf/int8",B@encode(c,True,8)),
                ("CH trueHalf/int16",B@encode(c,True,16)),
                ("DC",np.broadcast_to(samples.mean(0),ref.shape)),
                ("direct nearest",samples[np.floor(theta/width+1).astype(int)%n]),
                ("direct linear rgb9",np.stack([np.interp(theta,centres,
                    np.array([rgb9(s) for s in samples])[:,k],period=tau) for k in range(3)],axis=1))]:
                err=vals-ref
                transfer=np.pi/(1+np.arange(len(theta)//2+1)**2)
                irr=np.fft.irfft(np.fft.rfft(err,axis=0)*transfer[:,None],axis=0)
                ey=err@np.array([.2126,.7152,.0722])
                bend=(np.roll(ey,-20)+np.roll(ey,20)-2*ey)/2  # h=5 degrees
                data.setdefault((n,tag),[]).append((rms(err),rms(irr),bend))
    print("oriented RGB lobe; n, method; radiance RMS, diffuse RMS, p95 |5-deg excess chord| Y")
    for key,entries in data.items():
        print(*key,*[f"{v:.7f}" for v in (rms(np.array([e[0] for e in entries])),
              rms(np.array([e[1] for e in entries])),np.percentile(np.abs([e[2] for e in entries]),95))])


def projected(theta, p, radius):
    if radius==np.inf:
        return theta
    d=np.stack([np.cos(theta),np.sin(theta)],axis=-1)
    b=d@p
    hit=p+d*(-b+np.sqrt(b*b+radius**2-p@p))[...,None]
    return np.arctan2(hit[...,1],hit[...,0])


def rotating_source():
    # Walk around one emitter in an empty room. Constant distance and total
    # intensity; rotate its entire lobe. Only discretization may modulate DC.
    Y=np.array([.2126,.7152,.0722])
    angles=np.arange(256)*tau/256
    for count in (8,16):
        width=tau/count
        centres=(np.arange(count)-.5)*width
        rows=[]
        for phase in angles:
            integral=light(centres[:,None]+((np.arange(512)+.5)/512-.5)*width,phase).mean(1)
            packed=encode(ch(integral),False,8)
            # Directional reader facing the light everywhere: true irradiance
            # is constant; the fixed basis can still introduce angular aliases.
            transfer=np.pi/(1+np.r_[0,m]**2)
            aligned=(basis(phase)*transfer)@packed@Y
            rows.append([integral.mean(0)@Y, packed[0]@Y/np.sqrt(tau),
                         light(centres,phase).mean(0)@Y, aligned])
        amps=2*abs(np.fft.rfft(rows,axis=0))/len(angles)
        print("empty ring, bins/mode; integral DC, packed DC, point-sampled DC, aligned diffuse amplitudes",
              count,count,np.round(amps[count],7))


def parallax():
    # A stable reference at (0,0); circle painted with the analytic lobe or
    # emitter at infinity. Bin-integrated RGB rebinned by angular overlap.
    w=tau/8
    theta=(np.arange(8)[:,None]-1+(np.arange(256)+.5)/256)*w
    ref=light(theta,.31).mean(1)
    for real in (6,np.inf):
        for assumed in (6,12,np.inf):
            states=[]
            for t in range(96):
                offset=offsets()[t%16]
                origin=offset+4*np.floor(-offset/4)
                u,v=-origin/4
                bins=np.zeros((8,3))
                for i in (0,1):
                    for j in (0,1):
                        p=origin+4*np.array([i,j])
                        obs=light(projected(theta,p,real),.31).mean(1)
                        # Uniform source-bin means cover mapped intervals. Overlap in target radians.
                        edges=np.unwrap(projected((np.arange(9)-1)*w,p,assumed))
                        bounds=(np.arange(9)-1)*w
                        weights=sum(np.maximum(0,np.minimum(edges[1:]+k,bounds[1:,None])-
                            np.maximum(edges[:-1]+k,bounds[:-1,None])) for k in (-tau,0,tau))/w
                        assert np.max(abs(weights.sum(axis=1)-1))<1e-12
                        bins+=weights@obs*(u if i else 1-u)*(v if j else 1-v)
                state=bins if t==0 else .25*state+.75*bins
                if t>=80:
                    states.append(state)
            print("range real/assumed (cells), bin RMS, sparkle",real,assumed,
                  f"{rms(states-ref):.6f}",f"{rms(states-np.mean(states,axis=0)):.6f}")


def seal():
    # Same known-dense support at [2,6]^2. No extrapolation into a mixed rim.
    path=Path(__file__).resolve().parents[4]/"out/diagnostics/hrc-opaque-native/nw-seal-native-and-ch.txt"
    cells=np.full((9,9),np.nan)
    for line in path.read_text().splitlines():
        if not line.startswith("NW_SEAL_CELL "):
            continue
        _,x,y,incident,_=line.split()
        x,y=int(x)-880,int(y)-584
        if x<9 and y<9:
            word=int(incident,16)
            c=np.array([(word>>s)&511 for s in (0,9,18)])*2.**((word>>27)-24)
            cells[y,x]=c@np.array([.2126,.7152,.0722])
    assert np.isfinite(cells).all()
    fine=cells[:8,:8].reshape(4,2,4,2).mean((1,3))
    coarse=cells[:8,:8].reshape(2,4,2,4).mean((1,3))
    x,y=np.meshgrid(*[np.linspace(2,6,65)]*2)
    # Bilinear interpolation of actual decoded native incident is a fidelity
    # reference, not a claim that the discrete face choice is physically right.
    native=read(cells,x,y,(.5,.5),1)
    for name,field,o,h in (("2-cell",fine,1,2),("4-cell",coarse,2,4)):
        rec=read(field,x,y,(o,o),h)
        print("NW",name,"p95 absolute native error, p90 range",
              f"{np.percentile(abs(rec-native),95):.6f}",f"{np.ptp(np.percentile(rec,[5,95])):.6f}")


def work():
    for edge,planes in ((1024,1),(512,4),(1024,4)):
        top=int(np.log2(edge))-1
        interval=[planes*((edge//2)>>l)*edge*((2<<l)+1) for l in range(top+1)]
        r=planes*edge**2
        print("edge, planes, trace/up/sky/down/draw records",edge,planes,
              sum(interval[:2]),sum(interval[2:]),r,r*top,r)
    for pole in (.25,.5,.75):
        n=next(n for n in range(1,100) if pole**n<=.1)
        print("pole, t90 fresh, worst per-site interlace, t99 fresh",
              pole,n,4*n,next(n for n in range(1,100) if pole**n<=.01))


if __name__=="__main__":
    spatial()
    angle_tests()
    rotating_source()
    parallax()
    seal()
    work()
