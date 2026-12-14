"""Verify split parity, emit bounded raw measurements and summarize trial failures."""
import csv
import hashlib
import re
import struct
import sys
from pathlib import Path

import numpy as np
from scipy import ndimage

from baseline import here, metrics, TICKS, centres


root = Path(sys.argv[1])
reference = Path.home()/'.cache/ppr-contact32'


def counters(run):
    text = (root/run/'run.log').read_text(errors='replace')
    records = re.findall(r'TRIAL ((?:\d+ ){36}\d+)', text)
    assert len(records)==text.count('TRIAL '), run
    return np.array([list(map(int,s.split())) for s in records],dtype=np.int64)


def parity():
    with (here/'parity.csv').open('w') as f:
        out = csv.writer(f,lineterminator='\n')
        out.writerow(['bed','tick','O_sha256','S_sha256','identical_bytes'])
        for suffix,ticks in [('',TICKS),('-flat',(0,3480))]:
            for t in ticks:
                a = (Path(str(reference)+suffix)/f'O{t}/frozen.pprbasin').read_bytes()
                b = (root/('check'+suffix)/f'S{t}/frozen.pprbasin').read_bytes()
                assert a==b and len(a)==1966120, (suffix,t)
                out.writerow([suffix or 'pachinko',t,hashlib.sha256(a).hexdigest(),hashlib.sha256(b).hexdigest(),len(a)])
    print('Entire snapshot equal at all 23 states')


def stops():
    a = counters('probeB')
    assert np.array_equal(a[:,0],np.arange(1,86))
    assert not a[:-1,1].any() and a[-1,1]==512
    with (here/'reversals.csv').open('w') as f:
        out = csv.writer(f,lineterminator='\n')
        out.writerow('tick liquid outside_in outside_grid_stop inside_in inside_grid_stop contacts inside_after_grid_in after_kick_stop outside_grid_stop_Q_over'.split())
        for name,start in [('water',5),('magma',21)]:
            for row in a[:-1]:
                out.writerow([row[0],name,*row[start:start+8]])
            for lo in (1,45):
                print(name,lo,84,a[lo-1:-1,start:start+8].sum(axis=0))


def rejection():
    a = counters('probeB')
    for name in ['B85','repeat85','rejection']:
        b = counters(name)
        print(name,b[-1,:5],np.array_equal(a[:-1],b[:-1]))
        if name=='rejection':
            values=struct.unpack('<8f',struct.pack('<8I',*b[-1,13:21]))
            print('distance, closest, endpoint, t, dot, travel, normal d, rc',values)
    raw=(root/'B84/frozen.pprbasin').read_bytes()
    assert raw==(root/'repeat84/frozen.pprbasin').read_bytes()
    print('repeat84',hashlib.sha256(raw).hexdigest())


def partial():
    with (here/'prefix.csv').open('w') as stream:
        for t in [0,30,45,60,84]:
            data=(root/f'B{t}/frozen.pprbasin').read_bytes()
            rows=np.frombuffer(data,'<f4',offset=40,count=12288*24).reshape(-1,24)
            inv=np.frombuffer(data,'<u8',offset=40+12288*96).reshape(-1,8)
            stamp=hashlib.sha256(inv[:,[0,3,4,7]].tobytes()+rows[:,[13,15]].tobytes()).hexdigest()
            if not t:
                seed=stamp
                assert data==(reference/'O0/frozen.pprbasin').read_bytes()
            assert stamp==seed and np.isfinite(rows).all()
            for name,offset in [('water',3072),('magma',6144)]:
                liquid=rows[offset:offset+3072]
                x,y=(liquid[:,:2].astype(float)-[187,35]).T
                v=liquid[:,2:4].astype(float)*160
                if name=='water' and not t:
                    cohort=(abs(x)<4)&(y<66)
                    assert cohort.sum()==128
                stats,_=metrics(liquid[:,:2].astype(float),v,np.ones(len(x),bool))
                record=dict(tick=t,liquid=name,sha256=hashlib.sha256(liquid.tobytes()).hexdigest(),
                            outward=np.mean((np.sign(x)*v[:,0])[cohort]) if name=='water' else '',**stats)
                if not stream.tell():
                    table=csv.DictWriter(stream,fieldnames=list(record),lineterminator='\n')
                    table.writeheader()
                table.writerow(record)


def pool():
    with (here/'pool-comparison.csv').open('w') as stream,(here/'pool-comparison-rdf.csv').open('w') as bins:
        curves=csv.writer(bins,lineterminator='\n')
        curves.writerow(['mode','liquid','region',*np.round(centres,5)])
        for mode,d in [('O',Path(str(reference)+'-flat')/'O3480'),('B',root/'flatB')]:
            data=(d/'frozen.pprbasin').read_bytes()
            assert all((d/f'done{k}').read_text().split()==['3480',str(k)] for k in range(6))
            rows=np.frombuffer(data,'<f4',offset=40,count=12288*24).reshape(-1,24)
            inv=np.frombuffer(data,'<u8',offset=40+12288*96).reshape(-1,8)
            stamp=hashlib.sha256(inv[:,[0,3,4,7]].tobytes()+rows[:,[13,15]].tobytes()).hexdigest()
            if mode=='O':
                seed=stamp
            assert stamp==seed and np.isfinite(rows).all()
            for name,offset,origin in [('water',3072,155),('magma',6144,275)]:
                liquid=rows[offset:offset+3072]
                xy=liquid[:,:2].astype(float)
                u,y=(xy-[origin,35]).T
                bulk=(u>=6)&(u<90)&(y>=4)&(y<8)
                for region,mask in [('all',np.ones(len(xy),bool)),('bulk',bulk)]:
                    values,g=metrics(xy,liquid[:,2:4].astype(float)*160,mask)
                    record=dict(mode=mode,liquid=name,region=region,inventory=stamp,
                                rows=hashlib.sha256(liquid.tobytes()).hexdigest(),**values)
                    if not stream.tell():
                        table=csv.DictWriter(stream,fieldnames=list(record),lineterminator='\n')
                        table.writeheader()
                    table.writerow(record)
                    curves.writerow([mode,name,region,*np.round(g,6)])
                    print(mode,name,region,values['ordered'],values['nn_ring'],values['pairs45'])


def coverage():
    sys.path.insert(0,str(here.parent/'rendering'))
    from contributions import load
    with (here/'matched-air.csv').open('w') as stream:
        out=csv.writer(stream,lineterminator='\n')
        out.writerow('bed tick mode variant liquid wake_probes wake_render_hits wake_clearance large thin max_thin_area'.split())
        for tick in [0,30,45,60,3480]:
            flat=tick==3480
            for variant,d in [('O',Path(str(reference)+('-flat' if flat else ''))/f'O{tick}'),
                              ('B',root/('flatB' if flat else f'B{tick}'))]:
                rows=np.fromfile(d/'frozen.pprbasin','<f4',count=12288*24,offset=40).reshape(-1,24)
                water=rows[3072:6144,:2].astype(float)-3
                clearance=np.linalg.norm(np.maximum(abs(water-[184,78])-1.5,0),axis=1).min()
                for m in range(6):
                    samples,labels,*_=load(d,tick,m)
                    matrix=np.fromfile(d/f'stage{m}.camera','f',count=16).reshape(4,4).astype(float)
                    def axis(k,rec):
                        raster=rec[:,k]+1.25-.5*((rec[:,2].astype(int)>>k)&1)
                        return 3*((2*raster/labels.shape[1-k]-1)*(1-2*k)*(matrix[3,3]+.25)
                                  -matrix[3,k]-.25*matrix[2,k])/matrix[k,k]
                    x,y=axis(0,samples[0]),axis(1,samples[:,0])
                    pitch=1/np.mean(np.diff(x))
                    for liquid,origin in [('water',152),('magma',272)]:
                        u,v=np.searchsorted(x,[origin-1,origin+97])
                        a,b=np.searchsorted(-y,[-119,-31])
                        roi=samples[a:b,u:v]
                        body=roi[...,11]>0
                        holes,n=ndimage.label(ndimage.binary_fill_holes(body)&~body)
                        sizes=np.bincount(holes.ravel())
                        thin=[]
                        for i,sl in enumerate(ndimage.find_objects(holes),1):
                            if sizes[i]<=4:
                                continue
                            span=max(z.stop-z.start for z in sl)/pitch
                            area=sizes[i]/pitch**2
                            if span>=3 and area<=span:
                                thin.append(area)
                        wake=(abs(x[None,u:v]-184)<1.5)&(abs(y[a:b,None]-78)<1.5)
                        out.writerow(['flat' if flat else 'pachinko',tick,m,variant,liquid,wake.sum(),
                                      (wake&(body|(roi[...,4]>0))).sum(),clearance if liquid=='water' else '',
                                      (sizes[1:]>4).sum(),len(thin),max(thin,default=0)])


def gates():
    with (here/'gates.log').open('w') as stream:
        for d in sorted(root.glob('*.tests.*')):
            if not (d/'exit').exists():
                continue
            if stream.tell():
                print(file=stream)
            print(d.name,'exit', (d/'exit').read_text(),file=stream)
            text=(d/'run.log').read_text(errors='replace')
            lines=[s for s in text.splitlines() if any(k in s for k in (
                '[element-calibration]', 'TEST assert failed:', '[frontier-late-dig-collected]', '✅', 'FAILED:', '[impact]'))]
            print('\n'.join(s[:350] for s in lines[-8:]),file=stream)
            failed=[r[:5] for r in counters(d.name) if r[1]]
            for record in failed[:5]:
                print('signal flags node field row:',*record,file=stream)


for command in sys.argv[2:]:
    {'parity':parity,'stops':stops,'rejection':rejection,'partial':partial,'gates':gates,'pool':pool,
     'coverage':coverage}[command]()
