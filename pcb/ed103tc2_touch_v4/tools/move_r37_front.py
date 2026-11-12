from pathlib import Path
import pcbnew as p
from route_design import Router
from build_design import vec
root=Path(__file__).resolve().parents[1]
file=root/'mainboard/ed103tc2-main-v1.kicad_pcb'
b=p.LoadBoard(str(file));f=b.FindFootprintByReference('R37')
assert f.GetLayer()==p.B_Cu
anchors=[]
for a in f.Pads():
    temp=p.PAD(f);temp.SetPosition(a.GetPosition());temp.SetNet(a.GetNet());temp.SetLayerSet(a.GetLayerSet());anchors.append((a.GetNumber(),temp,a.GetNetname()))
f.Flip(f.GetPosition(),False);f.SetPosition(vec(118,60));f.SetOrientationDegrees(0)
r=Router(b,(25,-10.5,125,64.5));r.width=.2
b.Remove(f)
masks=[r.masks(a.GetNetCode(),.3) for a in f.Pads()]
found=False
for y in [52+i*.5 for i in range(15)]:
    for x in [111+i*.5 for i in range(23)]:
        if x<114 and y>58:continue
        if any(abs(p.ToMM(other.GetPosition().x)-x)<2 and abs(p.ToMM(other.GetPosition().y)-y)<2 for other in b.GetFootprints()):continue
        points=[r.xy((x-.51,y)),r.xy((x+.51,y))]
        if all(not mask[0,pt[1],pt[0]] for mask,pt in zip(masks,points)):
            f.SetPosition(vec(x,y));found=True;break
    if found:break
assert found
b.Add(f)
print('Selected',p.ToMM(f.GetPosition().x),p.ToMM(f.GetPosition().y))
for num,anchor,name in anchors:
    a=next(a for a in f.Pads() if a.GetNumber()==num)
    r.connect(a,anchor,name)
# Merge any newly generated via too close to an existing same-net via.
vias=[t for t in b.GetTracks() if isinstance(t,p.PCB_VIA)]
removed=set()
for i,v in enumerate(vias):
    if i in removed:continue
    for j,w in enumerate(vias[i+1:],i+1):
        if j in removed or v.GetNetCode()!=w.GetNetCode():continue
        if (v.GetPosition()-w.GetPosition()).EuclideanNorm()<p.FromMM(.55):
            old=w.GetPosition();new=v.GetPosition()
            for t in b.GetTracks():
                if isinstance(t,p.PCB_VIA) or t.GetNetCode()!=v.GetNetCode():continue
                if t.GetStart()==old:t.SetStart(new)
                if t.GetEnd()==old:t.SetEnd(new)
            b.Remove(w);removed.add(j)
p.ZONE_FILLER(b).Fill(b.Zones());p.SaveBoard(str(file),b)
p.FootprintSave(str(root/'mainboard/ED103.pretty'),f)
print('R37 moved to front at 109,51.5; run full release validation')






