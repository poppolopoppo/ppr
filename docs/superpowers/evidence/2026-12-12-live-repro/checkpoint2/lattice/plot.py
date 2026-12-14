"""Plot the measured water RDF and actual row centres; circles are the proposed contact geometry."""
import csv
from pathlib import Path
import sys
import numpy as np
from PIL import Image, ImageDraw, ImageFont

study,pool,out = map(Path,sys.argv[1:4])
canvas = Image.new('RGB',(1360,845),'#111822')
draw = ImageDraw.Draw(canvas)
font = ImageFont.truetype('DejaVuSans.ttf',16)
white = '#e9f1fa'
with (out/'rdf.csv').open() as stream:
    records = list(csv.reader(stream))
radius = np.array(records[0][6:],float)
colors = ['#73d4ef','#ffbf68','#a3e4a8']

for col,(bed,t,label) in enumerate([('pool',0,'Square seed'),('pool',3480,'Flat pool, 3480'),
                                    ('pachinko',180,'Pachinko, 180'),('pachinko',3480,'Pachinko, 3480')]):
    left = 20+col*335
    draw.text((left,12),label,white,font)
    for row,tag in enumerate('OL'):
        if bed=='pool':
            xy = np.fromfile(pool/tag/f'lab_water_tick_{t:04d}.pprbasin','<f4',offset=52).reshape(-1,24)[:,:2]
        else:
            xy = np.fromfile(study/f'{tag}{t}/frozen.pprbasin','<f4',offset=40+96*3072,count=3072*24).reshape(-1,24)[:,:2]
        tile = Image.new('RGB',(620,470),'#0b1017')
        d = ImageDraw.Draw(tile)
        for x,y in xy-[187,37]:
            u,v = 310+40*x,469-40*y
            if -10<=u<=630 and -10<=v<=480:
                d.ellipse((u-10,v-10,u+10,v+10),outline=colors[row],width=2)
                d.ellipse((u-2,v-2,u+2,v+2),fill=white)
        canvas.paste(tile.resize((310,235),Image.Resampling.LANCZOS),(left,44+row*245))
        draw.text((left+3,46+row*245),['O','L = C'][row],white,font)
    # Clip peaks only in the plot. The tables retain the central bin and the full peak.
    for j in range(4):
        y = 738-60*j
        draw.line((left+22,y,left+302,y),'#3e5066')
        draw.text((left,y-10),str(j),white,font)
    draw.line((left+162,552,left+162,738),white)
    for row,tag in enumerate('OL'):
        g, = [np.array(r[6:],float) for r in records[1:] if r[:5]==[bed,tag,'water',str(t),'all']]
        draw.line([(left+22+280*x,738-60*min(y,3)) for x,y in zip(radius,g) if x<=1.001],colors[row],3)
    for x in (0,.5,1):
        draw.text((left+16+280*x,743),str(x),white,font)
draw.text((20,775),'Top: O.  Bottom: L = C.  Fixed water crop above the basin floor; circle diameter 0.50 cell, not a rendered conic.',white,font)
draw.text((20,808),'g(r) over all 3,072 rows, clipped at 3; distance in cells. Cyan O, orange L/C (coincident curves overlap). White line: pitch.',white,font)
canvas.save(out/'water.png')
