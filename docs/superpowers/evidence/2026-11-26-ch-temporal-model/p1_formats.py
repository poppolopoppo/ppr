"""Wire bytes round-trip, per-order transfer errors, and signed quantization-only knee height."""
import numpy as np
from PIL import Image
from p1_readers import D,luminance,lattice,fit,read,knee,peaks,q95,S
from angular import Y0,Ym,project8,integrals,terms,tau


def rgbword(c):
    peak=c.max(-1)
    exp=np.clip(np.floor(np.log2(np.maximum(peak,1e-40)/511.5))+25,0,31).astype(int)
    q=np.floor(c*2.**(24-exp[...,None])+.5).astype(np.uint32)
    return np.asarray(q[...,0]|q[...,1]<<9|q[...,2]<<18|exp.astype(np.uint32)<<27,dtype='<u4')


def rgbdecode(w):
    return np.stack([(w>>i)&511 for i in (0,9,18)],axis=-1)*2.**((w>>27).astype(int)-24)[...,None]


def bfloat(s):
    u=np.asarray(s,dtype='<f4').view('<u4')
    return ((u+0x7fff+((u>>16)&1))>>16).astype('<u2')


def decbf(bits):
    return (bits.astype('<u4')<<16).view('<f4')


def codec(c,fmt):
    # c[N,7,3]; explicit wire dtype offsets (split texture/AC streams for C).
    c=np.asarray(c,dtype=np.float32)
    dc=rgbword(c[:,0]); ac=c[:,1:];M=np.max(abs(ac),axis=(1,2))
    if fmt in ('old','A'):
        row=np.zeros((len(c),32),'u1')
        row[:,:4]=dc.view('u1').reshape(-1,4)
        sc=(M/127).astype('<f4')
        # Old stores the step; A stores the common magnitude.
        row[:,4:8]=(sc if fmt=='old' else M).view('u1').reshape(-1,4)
        sc1=sc if fmt=='old' else (M/32767)
        def quant(a,s,Q):
            return np.clip(np.rint(a/np.where(s>0,s,1)[:,None,None]),-Q,Q)
        q1=quant(ac[:,:2],sc1,127 if fmt=='old' else 32767).astype('i1' if fmt=='old' else '<i2')
        last=8+6*q1.itemsize
        row[:,8:last]=q1.view('u1').reshape(len(c),-1)
        row[:,last:last+12]=quant(ac[:,2:],sc,127).astype('i1').view('u1').reshape(-1,12)
        w=row[:,:4].copy().view('<u4').ravel()
        mag=row[:,4:8].copy().view('<f4').ravel()
        s1=mag if fmt=='old' else mag/32767
        s2=mag if fmt=='old' else mag/127
        a1=row[:,8:last].copy().view(q1.dtype).reshape(-1,2,3)*s1[:,None,None]
        a2=row[:,last:last+12].view('i1').reshape(-1,4,3)*s2[:,None,None]
        return np.concatenate([rgbdecode(w)[:,None],a1,a2],axis=1)
    scbits=bfloat(M/127)
    sc=decbf(scbits)
    if fmt=='B':
        row=np.zeros((len(c),24),'u1')
        row[:,:4]=dc.view('u1').reshape(-1,4)
        carrier=row[:,4:]
        rgb=rgbdecode(row[:,:4].copy().view('<u4').ravel())
    else:
        tex=np.zeros((len(c),4),'<f2')
        tex[:,:3]=rgbdecode(dc)
        tex[:,3]=rgbdecode(dc)@np.array([.2126,.7152,.0722])
        rgb=tex[:,:3].astype(np.float32)
        assert np.array_equal(rgb,rgbdecode(dc))
        carrier=np.zeros((len(c),20),'u1')
    steps=sc[:,None,None]
    carrier[:,:18]=np.where(steps>0,np.clip(np.rint(ac/np.where(steps>0,steps,1)),-127,127),0).astype('i1').view('u1').reshape(-1,18)
    carrier[:,18:20]=scbits.view('u1').reshape(-1,2)
    decoded=carrier[:,:18].view('i1').reshape(-1,6,3)*decbf(carrier[:,18:20].copy().view('<u2').ravel())[:,None,None]
    return np.concatenate([rgb[:,None],decoded],axis=1)


def run():
    Y=luminance(np.asarray(Image.open(D/'p1-gap.png')))
    P,gx,gy,px,py,fx,fy=lattice(Y)
    scene=fit(Y)
    yy,xx=np.indices(P.shape)
    area=scene((xx-fx)*2*S,(yy-fy)*2*S)
    phases=np.linspace(0,tau,96,endpoint=False)
    ref=np.array([project8(integrals(t))[:7] for t in phases])
    # Both m1-dominant and m2/m3-dominant anisotropy in angular precision test.
    second=ref.copy();second[:,1:3]*=.04
    corpus=np.concatenate([ref,second])
    tt=terms(np.arange(256)*tau/256)
    phi=(3*xx+2*yy)%96
    shaped=ref[phi]*area[...,None,None]
    n=xx.size
    sites=[(l,k) for l in range(64,225,32) for _,k,*_ in peaks(Y,l,l+24) if 46<=k<=220]
    print('layout illumRMS  DC / m1 / m2 / m3 (in-plane angle x RGB x lobe); photo DC knee and signed delta vs old')
    print('also quantization-only irradiance spatial knee p95 by order on directional fixture, and total p95 pixel error')
    for fmt in ('old','A','B','C'):
        E=codec(corpus,fmt)-corpus
        rms=lambda a:np.sqrt(np.mean(a*a))
        irr=[rms(np.pi*Y0*E[:,0])]
        for m in (1,2,3):
            sl=slice(2*m-1,2*m+1)
            irr.append(rms((tt[:,2*m-2:2*m] @ E[:,sl])*np.pi*Ym/(1+m*m)))
        # Scalar test holds the reader fixed (incl its half-luma bound) across formats.
        shape=np.zeros((n,7,3));shape[:,0]=np.maximum(0,P.reshape(-1,1))/Y0
        Q=codec(shape,fmt)[:,0,0].reshape(P.shape)*Y0
        current=Y+read(Q,gx,gy,'cross6')-read(P,gx,gy,'linear')
        heights=np.array([knee(current,l,l+24,k,6) for l,k in sites])
        if fmt=='old': old=heights
        print(fmt,*(f'{v:.8f}' for v in [*irr,q95(heights),q95(heights-old)]))
        E=(codec(shaped.reshape(-1,7,3),fmt).reshape(shaped.shape)-shaped)
        maps=[E[:,:,0]*Y0*np.pi]
        for m in (1,2,3):
            maps.append((E[:,:,2*m-1]*np.cos(m*.71)+E[:,:,2*m]*np.sin(m*.71))*Ym*np.pi/(1+m*m))
        # Full terrain reader: ordinary bilinear AC and DC. This is not the background.
        pixels=[sum(w*read(M[:,:,c],gx,gy,'linear') for c,w in enumerate((.2126,.7152,.0722))) for M in maps]
        bands=[q95(np.array([knee(p,l,l+24,k,6) for l,k in sites])) for p in pixels]
        print('   directional',*(f'{v:.9f}' for v in [*bands,q95(sum(pixels)[48:221,64:261])]))


if __name__=='__main__': run()
