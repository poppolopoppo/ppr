"""Verify the frozen matrix, aggregate without mixing modes or materials, and plot witnesses."""
import csv
import sys
from pathlib import Path
import numpy as np
from PIL import Image, ImageDraw
from capture import ticks, here
sys.path.insert(0,str(here.parent/'rendering'))
from contributions import load

root = Path(sys.argv[1])
short = (0,180,360,660)

for t in ticks:
    o,l,c = [np.fromfile(root/f'{tag}{t}/stage0.rows','u4').reshape(-1,6) for tag in 'OLC']
    for other in (o,l):
        assert np.array_equal(other[:3072],c[:3072]) and np.array_equal(other[9216:],c[9216:])
    assert np.array_equal(l[3072:6144],c[3072:6144])
assert len({(root/f'{tag}0/frozen.pprbasin').read_bytes() for tag in 'OLC'})==1


def total(rows,field):
    return sum(int(r[field]) for r in rows)


def read(tag,name):
    with (here/tag/(name+'.csv')).open() as f:
        return list(csv.DictReader(f))


with (here/'summary.csv').open('w') as stream:
    w = csv.writer(stream,lineterminator='\n')
    w.writerow('series tag mode material small large largest sites area perimeter mae absent depth density other terrain air supported pockets closed residual streams bubble wall splitter wake old'.split())
    for tag in ('O','L','C','R0','R35','R50','R65'):
        full = tag not in ('R50','R65')
        states = read(tag,'state')
        assert len(states)==6*len(ticks if full else short)
        if tag.startswith('R'):
            ref = {(r['tick'],r['mode']):r for r in read('C','state')}
            for r in states:
                assert all(r[k]==ref[r['tick'],r['mode']][k] for k in 'rows frozen history conic camera terrain phase'.split())
        openings = read(tag,'openings')
        for r in openings:
            assert int(r['count'])==sum(int(r[k]) for k in ('terrain','air','label','visibility','density'))
            assert int(r['count'])==sum(int(r['raw_'+k]) for k in ('absent','depth','density','other'))
        data = [read(tag,f) for f in ('coverage','stages','paired','controls')]
        assert not total(data[-1],'flagged')
        for series in (['full','sweep'] if full else ['sweep']):
            for mode in range(6):
                for mat in ('water','magma','sand','snow','clay'):
                    c,s,p,n = [[r for r in rows if int(r['mode'])==mode and r['material']==mat and
                                (series=='full' or int(r['tick']) in short)] for rows in data]
                    assert len(c)==(len(ticks) if series=='full' else len(short))
                    big = [r for r in s if r['size']=='large']
                    assert len(p)==sum(1 for r in p if int(r['remaining'])<=int(r['total']))
                    w.writerow([series,tag,mode,mat,total(c,'small'),total(c,'large'),max(float(r['largest']) for r in c),
                                total(c,'sites'),*[round(sum(float(r[k]) for r in c),5) for k in ('area','perimeter')],
                                round(np.mean([float(r['rgb_mae']) for r in c]),7),
                                *[total(big,k) for k in 'absent depth density other terrain air support defects'.split()],
                                sum(int(r['remaining'])==0 for r in p),total(p,'remaining'),
                                *[total([r for r in n if r['kind']==k],'covered')
                                  for k in 'streams bubble wall splitter wake old'.split()]])

sheet = Image.new('RGB',(1260,4*220))
draw = ImageDraw.Draw(sheet)
for i,(tick,x,y,width,height,variants) in enumerate([
        (180,503,561,192,90,('O','L','C')), (360,900,520,192,90,('O','L','C')),
        (180,907,433,42,20,('C','R0','R35')), (360,553,604,42,20,('C','R0','R35'))]):
    for j,tag in enumerate(variants):
        s,*_ = load(root/f'{tag}{tick}',tick,0)
        alpha = s[y-height//2:y+height//2,x-width//2:x+width//2,11]
        im = Image.fromarray(np.uint8(255*np.clip(alpha,0,1))).resize((416,196),Image.Resampling.NEAREST)
        sheet.paste(im,(j*420,i*220+20))
        draw.text((j*420,i*220),f'{tag}   tick {tick}   P1 4x   alpha   centre ({x},{y})',fill='white')
        if i>=2:
            draw.rectangle((j*420+207,i*220+117,j*420+218,i*220+128),outline='red')
sheet.save(here/'witnesses.png')

# Same display transform on the synchronized linear RGB, not the debug alpha.
sheet = Image.new('RGB',(3*480,4*228))
draw = ImageDraw.Draw(sheet)
for i,(tick,x,y,variants) in enumerate([
        (180,510,556,('O','L','C')), (360,905,515,('O','L','C')),
        (180,907,433,('C','R0','R35')), (360,553,574,('C','R0','R35'))]):
    for j,tag in enumerate(variants):
        hdr = load(root/f'{tag}{tick}',tick,0)[4]
        rgb = np.maximum(0,hdr[y-51:y+51,x-119:x+119,:3].astype(float))
        im = Image.fromarray(np.uint8(255*(rgb/(1+rgb))**(1/2.2)))
        sheet.paste(im.resize((476,204),Image.Resampling.NEAREST),(480*j,228*i+20))
        draw.text((480*j,228*i),f'{tag}   tick {tick}   P1 4x   resolved HDR',fill='white')
sheet.save(here/'scene.png')
