import pcbnew as p,math
from pathlib import Path
from route_design import Router
from build_design import vec,pos
r=Path(__file__).resolve().parents[1];b=p.LoadBoard(str(r/'after_SW3.kicad_pcb'));old=p.LoadBoard(str(r/'baseline_interface_v3.kicad_pcb'))
b.FindFootprintByReference('J9').SetPosition(vec(104,-2))
router=Router(b,(25,-10.5,125,64.5));router.width=.2
refs=['U14','C48','C49']
for ref in refs:
 f=b.FindFootprintByReference(ref);o=old.FindFootprintByReference(ref)
 if ref in ['U14','C48','C49']:
  f.SetPosition(vec(0,0))
  maps={a.GetNetname():router.masks(a.GetNetCode(),.26) for a in f.Pads()}
  found=False
  for yy in [25+i for i in range(12)]:
   for xx in [29+i for i in range(9)]:
    f.SetPosition(vec(xx,yy))
    if all(not maps[a.GetNetname()][0,router.xy(pos(a))[1],router.xy(pos(a))[0]] for a in f.Pads()):found=True;break
   if found:break
  assert found,ref
 if ref in ['D9','D8']:
  preferred=86 if ref=='D9' else 89
  found=False
  for yy in [-6,-4,-2,1,3]:
   for xx in [preferred,preferred+1,preferred+2]:
    f.SetPosition(vec(xx,yy));f.SetOrientationDegrees(90)
    if all(not router.masks(a.GetNetCode(),.26)[0,router.xy(pos(a))[1],router.xy(pos(a))[0]] for a in f.Pads() if a.GetNetCode()>0):found=True;break
   if found:break
  assert found,ref
 for a in f.Pads():
  if a.GetNetCode()<=0 or a.GetNetname().startswith('unconnected-'):continue
  anchor=next(x for x in o.Pads() if x.GetNumber()==a.GetNumber())
  if ref in ['U14','C48','C49'] and a.GetNetname()!='GND':
   candidates=[v for ff in b.GetFootprints() if ff.GetReference() not in ['U14','C48','C49'] for v in ff.Pads() if v.GetNetname()==a.GetNetname()]
   anchor=min(candidates,key=lambda v:math.dist(pos(a),pos(v)))
  if a.GetNetname()=='GND':
   vs=[v for v in b.GetTracks() if isinstance(v,p.PCB_VIA) and v.GetNetname()=='GND']
   v=min(vs,key=lambda v:math.dist(pos(v),pos(a)))
   anchor=p.PAD(f);anchor.SetPosition(v.GetPosition());anchor.SetNet(a.GetNet());ls=p.LSET();ls.AddLayer(p.B_Cu);anchor.SetLayerSet(ls)
  print('Connecting',ref,a.GetNumber(),flush=True)
  router.connect(a,anchor,a.GetNetname())
 p.SaveBoard(str(r/('after_'+ref+'.kicad_pcb')),b)
p.ZONE_FILLER(b).Fill(b.Zones());p.SaveBoard(str(r/'mainboard/ed103tc2-main-v1.kicad_pcb'),b)
