"""Export a nonconductive thickness/outline gauge, not a fabrication file."""
from pathlib import Path
from collections import Counter, defaultdict
from zipfile import ZipFile
from math import sin, cos, tau, dist
import struct
import sys
import numpy as np
from mapbox_earcut import triangulate_float64
from audit import BASE, field, inspect, items, require


def gauge(folder):
    with ZipFile(next(BASE.glob('P18D1_*.zip'))) as z:
        board, loc, *_ = inspect(z)
    adj = defaultdict(list)
    for edge in items(board,'gr_line'):
        if field(edge,'layer') != ['Edge.Cuts']:
            continue
        a,b = tuple(field(edge,'start')),tuple(field(edge,'end'))
        adj[a].append(b)
        adj[b].append(a)
    require(len(adj)==37 and all(len(v)==2 for v in adj.values()),'outline')
    poly = [min(adj)]
    while True:
        p=poly[-1]
        nxt=next(n for n in adj[p] if len(poly)==1 or n!=poly[-2])
        if nxt==poly[0]:
            break
        require(nxt not in poly,'invalid edge')
        poly.append(nxt)
    require(len(poly)==len(adj),'disconnected')
    # Drop redundant collinear vertices on the long edges, as earcut does.
    poly=[b for a,b,c in zip(poly[-1:]+poly[:-1],poly,poly[1:]+poly[:1])
          if abs(dist(a,b)+dist(b,c)-dist(a,c))>1e-10]
    pts=[(x-25,68.6-y) for x,y in poly]
    if sum(a*d-b*c for (a,b),(c,d) in zip(pts,pts[1:]+pts[:1]))<0:
        pts.reverse()
    ends=[len(pts)]
    for ref in ('H1','H2','H3','H4'):
        _,x,y,_=loc[ref]
        fp=next(f for f in items(board,'footprint') if ['Reference',ref] in [p[1:3] for p in items(f,'property')])
        pad,=items(fp,'pad')
        require(field(pad,'drill')==[2.2] and field(pad,'at')[:2]==[0,0],ref)
        pts.extend((x-25+1.1*cos(tau*j/64),68.6-y-1.1*sin(tau*j/64)) for j in range(64))
        ends.append(len(pts))
    xy=np.array(pts)
    faces=triangulate_float64(xy,np.array(ends,dtype='uint32')).reshape(-1,3).astype(int)
    n=len(pts)
    v=np.array([(x,y,z) for z in (0,1.6) for x,y in pts],dtype='<f4')
    tris=[tuple(t+n) for t in faces]+[tuple(reversed(t)) for t in faces]
    for i,j in zip([0]+ends,ends):
        for a in range(i,j):
            b=a+1 if a+1<j else i
            tris.extend([(a,b,b+n),(a,b+n,a+n)])
    edgecount=Counter((a,b) for t in tris for a,b in zip(t,t[1:]+t[:1]))
    require(all(edgecount[b,a]==k==1 for (a,b),k in edgecount.items()),'not watertight')
    data=bytearray(struct.pack('<80sI',b'P18D1 NONCONDUCTIVE OUTLINE GAUGE ONLY mm',len(tris)))
    for t in tris:
        a,b,c=v[list(t)]
        normal=np.cross(b-a,c-a)
        require(np.linalg.norm(normal)>0,'degenerate')
        data.extend(struct.pack('<12fH',*(normal/np.linalg.norm(normal)),*a,*b,*c,0))
    require(np.allclose(np.ptp(v,axis=0),[128,91.1,1.6]),'bounds')
    folder.mkdir(exist_ok=True,parents=True)
    (folder/'P18D1_outline_only.stl').write_bytes(data)
    print('gauge',np.ptp(v,axis=0),'triangles',len(tris),'paired edges',len(edgecount)//2)


if __name__=='__main__':
    gauge(Path(sys.argv[1]))
