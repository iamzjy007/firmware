"""Route ONLY the new low-voltage peripherals; preserve upstream HV routing.

Conservative raster A* is followed by KiCad's real geometric DRC. The latter,
not this router, is the acceptance check. No violations are suppressed.
"""
import heapq
import itertools
import json
import math
import os
from pathlib import Path
import sys
import time

import numpy as np
from PIL import Image, ImageDraw
import pcbnew as pcb
from build_design import ROOT, CLI, mm, vec, pos, net, track, via, pad


class Router:
    def __init__(self,b,bounds,step=.1,touch=False):
        self.b=b;self.x0,self.y0,self.x1,self.y1=bounds;self.step=step
        self.nx=round((self.x1-self.x0)/step)+1;self.ny=round((self.y1-self.y0)/step)+1
        self.layers=[pcb.F_Cu,pcb.B_Cu] if touch else [pcb.F_Cu,pcb.B_Cu,pcb.In2_Cu,pcb.In1_Cu]
        self.touch=touch;self.width=.2 if touch else .25

    def xy(self,p):return (round((p[0]-self.x0)/self.step),round((p[1]-self.y0)/self.step))
    def real(self,p):return (p[0]*self.step+self.x0,p[1]*self.step+self.y0)

    def masks(self,code,margin):
        images=[Image.new('1',(self.nx,self.ny)) for _ in self.layers]
        draws=[ImageDraw.Draw(i) for i in images]
        # Perimeter margin: no copper near the edge; originals are retained.
        edge=.5/self.step
        for dr in draws:
            dr.rectangle((0,0,self.nx-1,self.ny-1),outline=1,width=math.ceil(edge))
            if self.touch:
                # No new digital routes underneath the touch electrodes.
                dr.rectangle((0,0,self.nx-1,round((20.2-self.y0)/self.step)),fill=1)
        for f in self.b.GetFootprints():
            for p in f.Pads():
                if p.GetNetCode()==code and p.GetAttribute()!=pcb.PAD_ATTRIB_NPTH:continue
                x,y=pos(p);sz=p.GetSize();w,h=pcb.ToMM(sz.x),pcb.ToMM(sz.y)
                a=math.radians(p.GetOrientationDegrees())
                # Rotated rectangle expanded by clearance; conservative for
                # roundrect pads. Round/oval THT pads use their actual envelope.
                pts=[]
                for dx,dy in [(-w/2,-h/2),(-w/2,h/2),(w/2,h/2),(w/2,-h/2)]:
                    pts.append(self.xy((x+dx*math.cos(a)+dy*math.sin(a),y-dx*math.sin(a)+dy*math.cos(a))))
                rad=math.ceil(margin/self.step-1e-9)
                for li,layer in enumerate(self.layers):
                    if not p.IsOnLayer(layer) and p.GetAttribute()!=pcb.PAD_ATTRIB_NPTH:continue
                    dr=draws[li]
                    if p.GetShape()==pcb.PAD_SHAPE_CIRCLE:
                        xx,yy=self.xy((x,y));r=(max(w,h)/2+margin)/self.step
                        dr.ellipse((xx-r,yy-r,xx+r,yy+r),fill=1)
                    else:
                        dr.polygon(pts,fill=1)
                        dr.line(pts+[pts[0]],fill=1,width=rad*2+1,joint='curve')
                        for xx,yy in pts:dr.ellipse((xx-rad,yy-rad,xx+rad,yy+rad),fill=1)
        for t in self.b.GetTracks():
            if t.GetNetCode()==code:continue
            if isinstance(t,pcb.PCB_VIA):
                xx,yy=self.xy(pos(t));r=(pcb.ToMM(t.GetWidth(pcb.F_Cu))/2+margin)/self.step
                for dr in draws:dr.ellipse((xx-r,yy-r,xx+r,yy+r),fill=1)
            else:
                layer=t.GetLayer()
                if layer not in self.layers:continue
                a=(pcb.ToMM(t.GetStart().x),pcb.ToMM(t.GetStart().y));z=(pcb.ToMM(t.GetEnd().x),pcb.ToMM(t.GetEnd().y))
                r=(pcb.ToMM(t.GetWidth())/2+margin)/self.step
                dr=draws[self.layers.index(layer)];aa=self.xy(a);zz=self.xy(z)
                dr.line([aa,zz],fill=1,width=math.ceil(r*2)+1)
                for xx,yy in [aa,zz]:dr.ellipse((xx-r,yy-r,xx+r,yy+r),fill=1)
        return np.stack([np.array(i,dtype=np.bool_) for i in images])

    def pad_layers(self,p):
        return [i for i,l in enumerate(self.layers) if p.IsOnLayer(l)]

    def connect(self,pa,pb,name):
        code=net(self.b,name).GetNetCode()
        blocked=self.masks(code,.16+self.width/2)
        via_blocked=np.any(self.masks(code,.2+.3),axis=0)
        a=self.xy(pos(pa));z=self.xy(pos(pb))
        starts=[(li,*a) for li in self.pad_layers(pa)]
        goals={(li,*z) for li in self.pad_layers(pb)}
        if not goals or not starts:raise RuntimeError('No pad layers')
        for li,x,y in starts|goals if isinstance(starts,set) else starts+list(goals):
            if blocked[li,y,x]:
                # Do NOT clear obstructions around pads: an impossible escape
                # must be fixed in placement rather than hidden in the router.
                print('Endpoint close to other copper',name,(li,x,y),flush=True)
        h=lambda x,y:max(abs(x-z[0]),abs(y-z[1]))+.41421356*min(abs(x-z[0]),abs(y-z[1]))
        q=[];seq=itertools.count();best={};prev={}
        for start in starts:
            best[start]=0;heapq.heappush(q,(h(start[1],start[2]),next(seq),0,start))
        reached=None;expanded=0;t0=time.time()
        moves=[(1,0,1),(-1,0,1),(0,1,1),(0,-1,1),(1,1,1.4142),(1,-1,1.4142),(-1,1,1.4142),(-1,-1,1.4142)]
        while q:
            _,_,g,u=heapq.heappop(q)
            if g!=best.get(u):continue
            if u in goals:reached=u;break
            expanded+=1
            if expanded>1500000:break
            li,x,y=u
            for dx,dy,cost in moves:
                xx,yy=x+dx,y+dy
                if not(0<=xx<self.nx and 0<=yy<self.ny) or blocked[li,yy,xx]:continue
                if dx and dy and (blocked[li,y,xx] or blocked[li,yy,x]):continue
                v=(li,xx,yy);ng=g+cost*(1+.03*li)
                if ng<best.get(v,1e30):
                    best[v]=ng;prev[v]=u;heapq.heappush(q,(ng+h(xx,yy),next(seq),ng,v))
            if not via_blocked[y,x]:
                for lj in range(len(self.layers)):
                    if lj==li or blocked[lj,y,x]:continue
                    v=(lj,x,y);ng=g+45
                    if ng<best.get(v,1e30):
                        best[v]=ng;prev[v]=u;heapq.heappush(q,(ng+h(x,y),next(seq),ng,v))
        if reached is None:
            raise RuntimeError(f'Cannot route {name} {pos(pa)} -> {pos(pb)}; expanded {expanded}')
        path=[reached]
        while path[-1] in prev:path.append(prev[path[-1]])
        path.reverse()
        # Compress runs of identical direction; preserve exact pad centres.
        points=[pos(pa)];layer=path[0][0];old_dir=None
        for i in range(1,len(path)):
            a1,a2=path[i-1],path[i]
            if a1[0]!=a2[0]:
                points.append(self.real(a1[1:]));track(self.b,points,name,self.layers[layer],self.width)
                via(self.b,self.real(a1[1:]),name);points=[self.real(a2[1:])];layer=a2[0];old_dir=None
            else:
                dd=(a2[1]-a1[1],a2[2]-a1[2])
                if old_dir is not None and dd!=old_dir:points.append(self.real(a1[1:]))
                old_dir=dd
        points.append(self.real(path[-1][1:]));points.append(pos(pb))
        track(self.b,points,name,self.layers[layer],self.width)
        print('Routed',name,pa.GetParentFootprint().GetReference()+'.'+pa.GetNumber(),
              pb.GetParentFootprint().GetReference()+'.'+pb.GetNumber(),expanded,round(time.time()-t0,2),'s',flush=True)


def sync(b,directory):
    """Schematic netlist is authoritative; compare every numbered pad."""
    import xml.etree.ElementTree as ET
    root=ET.parse(directory/'netlist.xml').getroot();lookup={}
    for n in root.find('nets'):
        for p in n:lookup[(p.get('ref'),p.get('pin'))]=n.get('name')
    for f in b.GetFootprints():
        for p in f.Pads():
            key=(f.GetReference(),p.GetNumber())
            nn=lookup.get(key)
            if nn:p.SetNet(net(b,nn))
    return lookup


def plane(b,name,layer,coords):
    z=pcb.ZONE(b);z.SetLayer(layer);z.SetNet(net(b,name))
    z.SetLocalClearance(mm(.25));z.SetThermalReliefGap(mm(.3));z.SetThermalReliefSpokeWidth(mm(.3))
    z.SetPadConnection(pcb.ZONE_CONNECTION_FULL)
    z.SetMinThickness(mm(.2));poly=z.Outline();poly.NewOutline()
    z.SetAssignedPriority(1)
    for x,y in coords:poly.Append(mm(x),mm(y))
    b.Add(z);return z


def main():
    which=sys.argv[1]
    directory=ROOT/which
    path=next(directory.glob('*.kicad_pcb'))
    b=pcb.LoadBoard(str(path));sync(b,directory)
    touch=which=='touchboard'
    gnd='/GND' if touch else 'GND'
    power='/3.3V' if touch else '3.3V'
    r=Router(b,(-.1,-.1,98.1,36.1) if touch else (24.5,-11,125.5,65),touch=touch)
    fs={f.GetReference():f for f in b.GetFootprints()}
    newrefs=set(fs) if touch else {'J8','J9','R34','R35','R36','C43','C44','SW1','SW2'}
    if touch:
        plane(b,gnd,pcb.B_Cu,[(.5,20.5),(97.5,20.5),(97.5,35.5),(.5,35.5)])
    else:
        plane(b,'GND',pcb.In1_Cu,[(25.5,-10),(124.5,-10),(124.5,16),(25.5,16)])
        plane(b,'3.3V',pcb.In2_Cu,[(25.5,-10),(124.5,-10),(124.5,10),(25.5,10)])
    # Ground/power pads reach dedicated planes through through-hole pads or
    # short escape vias. Subsequent geometric checks validate the escapes.
    for f in fs.values():
        if f.GetReference() not in newrefs:continue
        for p in f.Pads():
            nn=p.GetNetname()
            if nn!=gnd and not (not touch and nn==power):continue
            if p.GetAttribute()==pcb.PAD_ATTRIB_PTH:continue
            if not nn:continue
            x,y=pos(p)
            blocked=r.masks(p.GetNetCode(),.2+.3)
            small=r.masks(p.GetNetCode(),.2+.15)
            choices=[]
            for distance in [.8,1.0,1.2,1.5,1.8,2.2]:
                for angle in [90,-90,0,180,45,135,-45,-135]:
                    a=math.radians(angle);vv=(x+distance*math.cos(a),y+distance*math.sin(a))
                    xx,yy=r.xy(vv)
                    if not (0<=xx<r.nx and 0<=yy<r.ny) or np.any(blocked[:,yy,xx]):continue
                    li=0 # New SMD parts are on front.
                    samples=[r.xy((x+(vv[0]-x)*t/20,y+(vv[1]-y)*t/20)) for t in range(21)]
                    if any(small[li,sy,sx] for sx,sy in samples):continue
                    choices.append(vv)
                if choices:break
            if not choices:raise RuntimeError(f'No safe power/ground via escape {f.GetReference()}.{p.GetNumber()}')
            vv=choices[0]
            via(b,vv,nn);track(b,[(x,y),vv],nn,width=.3)
    allpads={}
    for f in fs.values():
        for p in f.Pads():
            if p.GetNetCode()>0:allpads.setdefault(p.GetNetname(),[]).append(p)
    for nn,ps in sorted(allpads.items()):
        if nn==gnd or (not touch and nn==power):continue
        if touch and nn.startswith('/KEY_'):continue # fanout already routed
        if nn.startswith('unconnected-'):continue
        new=[p for p in ps if p.GetParentFootprint().GetReference() in newrefs]
        if len(ps)<2 or not new:continue
        old=[p for p in ps if p.GetParentFootprint().GetReference() not in newrefs]
        connected=old[:] if old else [new.pop(0)]
        while new:
            _,pi,pj=min((math.dist(pos(a),pos(z)),i,j) for i,a in enumerate(new) for j,z in enumerate(connected))
            a=new.pop(pi);z=connected[pj]
            r.connect(a,z,nn);connected.append(a)
    if touch:
        r.connect(pad(fs['U1'],2),pad(fs['C1'],2),gnd)
        # The generic router can place two ground stitching vias almost on
        # top of one another beside U1.2.  Merge this pair while preserving
        # continuity on both copper layers.
        gnd_vias=[item for item in b.GetTracks()
                   if isinstance(item,pcb.PCB_VIA) and item.GetNetname()==gnd]
        for i,first in enumerate(gnd_vias):
            for second in gnd_vias[i+1:]:
                a,z=pos(first),pos(second)
                if .001<math.dist(a,z)<.55:
                    b.Remove(second)
                    track(b,[z,a],gnd,layer=pcb.F_Cu,width=.25)
                    track(b,[z,a],gnd,layer=pcb.B_Cu,width=.25)
                    break
    else:
        r.connect(pad(fs['J8'],1),pad(fs['J2'],1),power)
    pcb.ZONE_FILLER(b).Fill(b.Zones())
    pcb.SaveBoard(str(path),b)
    print('Saved routed',path,flush=True)


if __name__=='__main__':main()
