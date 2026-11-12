import pcbnew as p,json,math,shutil
from pathlib import Path
from route_design import Router
from build_design import pos,vec
r=Path(__file__).resolve().parents[1];fpath=r/'mainboard/ed103tc2-main-v1.kicad_pcb';b=p.LoadBoard(str(fpath))
shutil.copy2(fpath,r/'before_refine.kicad_pcb')
changes={'D9':(83,-8,0),'D8':(83,-5,0),'SW1':(45,16,0),'SW2':(53,16,0),'C49':(33,35,0),'C48':(30,35,90)}
anchors=[]
for ref,(x,y,angle) in changes.items():
 f=b.FindFootprintByReference(ref)
 for a in f.Pads():
  if not a.GetNetname() or a.GetNetname().startswith('unconnected-'):continue
  q=p.PAD(f);q.SetPosition(a.GetPosition());q.SetLayerSet(a.GetLayerSet());q.SetNet(a.GetNet());anchors.append((a,q,a.GetNetname()))
 f.SetPosition(vec(x,y));f.SetOrientationDegrees(angle);f.Reference().SetVisible(False);f.Value().SetVisible(False)
# Move USB inward 0.8mm, extending existing fanout only at its pad endpoints.
f=b.FindFootprintByReference('J1');oldpads=[(a.GetPosition(),a.GetNetCode()) for a in f.Pads()];f.SetPosition(vec(75,-8))
for t in b.GetTracks():
 if isinstance(t,p.PCB_VIA):continue
 for old,n in oldpads:
  if t.GetNetCode()!=n:continue
  if t.GetStart()==old:t.SetStart(old+vec(0,.8))
  if t.GetEnd()==old:t.SetEnd(old+vec(0,.8))
router=Router(b,(25,-10.5,125,64.5));router.width=.2
# Repair connectivity from KiCad's island report after removal of obsolete stubs.
p.ZONE_FILLER(b).Fill(b.Zones());p.SaveBoard(str(fpath),b)
shutil.copy2(r.parent/'ed103tc2_touch_v3_cost/mainboard/ed103tc2-main-v1.kicad_pro',r/'mainboard/ed103tc2-main-v1.kicad_pro')
