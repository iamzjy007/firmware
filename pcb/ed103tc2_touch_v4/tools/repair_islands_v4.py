import pcbnew as p,json,subprocess
from pathlib import Path
from route_design import Router
from build_design import pos,vec,CLI
r=Path(__file__).resolve().parents[1];f=r/'mainboard/ed103tc2-main-v1.kicad_pcb';report=r/'mainboard/drc-v4.json'
b=p.LoadBoard(str(f));parent=next(iter(b.GetFootprints()))
for step in range(80):
 p.ZONE_FILLER(b).Fill(b.Zones());p.SaveBoard(str(f),b)
 subprocess.run([str(CLI),'pcb','drc','--format','json','-o',str(report),str(f)],capture_output=True,check=True)
 d=json.loads(report.read_text(encoding='utf8'));pending=d['unconnected_items']
 print('Remaining islands',len(pending),flush=True)
 if not pending:break
 lookup={str(a.m_Uuid.AsString()):a for ff in b.GetFootprints() for a in ff.Pads()}
 lookup.update({str(t.m_Uuid.AsString()):t for t in b.GetTracks()})
 lookup.update({str(t.m_Uuid.AsString()):t for t in b.Zones()})
 routed=False
 for violation in pending:
  anchors=[]
  for item in violation['items']:
   obj=lookup.get(item['uuid'])
   if obj is None:break
   if isinstance(obj,p.PAD):anchors.append(obj);continue
   a=p.PAD(parent);a.SetNet(obj.GetNet());a.SetPosition(vec(item['pos']['x'],item['pos']['y']));ls=p.LSET()
   for layer in [p.F_Cu,p.B_Cu,p.In1_Cu,p.In2_Cu]:
    if obj.IsOnLayer(layer):ls.AddLayer(layer)
   a.SetLayerSet(ls);anchors.append(a)
  if len(anchors)!=2:continue
  try:
   route=Router(b,(25,-10.5,125,64.5),step=.05);route.width=.2
   route.connect(anchors[0],anchors[1],anchors[0].GetNetname());routed=True;break
  except RuntimeError as e:print('Deferred',str(e),flush=True)
 if not routed:raise RuntimeError('No remaining island could be routed safely')
else:raise RuntimeError('Repair iteration limit reached')
