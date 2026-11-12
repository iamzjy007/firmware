from pathlib import Path
import json,sexpdata as sx,pcbnew as p,subprocess
from build_design import tag,child,dump,via,CLI
r=Path(__file__).resolve().parents[1];f=r/'mainboard/ed103tc2-main-v1.kicad_pcb';report=r/'mainboard/drc-v4.json'
b=p.LoadBoard(str(f));d=json.loads(report.read_text(encoding='utf8'))
bad={i['uuid'] for v in d['violations'] if v['type']=='clearance' for i in v['items']}
ts=[t for t in b.GetTracks() if not isinstance(t,p.PCB_VIA) and t.GetLayer()==p.F_Cu and t.GetNetname()=='/VIN_RAW']
chain={t.m_Uuid.AsString():t for t in ts if t.m_Uuid.AsString() in bad};points=set()
for t in chain.values():points.update([(t.GetStart().x,t.GetStart().y),(t.GetEnd().x,t.GetEnd().y)])
for _ in range(len(ts)):
 for t in ts:
  ends={(t.GetStart().x,t.GetStart().y),(t.GetEnd().x,t.GetEnd().y)}
  if ends & points:chain[t.m_Uuid.AsString()]=t;points|=ends
for t in chain.values():t.SetLayer(p.B_Cu)
for x,y in points:
 needs=any(t.GetLayer()==p.F_Cu and t.GetNetname()=='/VIN_RAW' and (t.GetStart()==p.VECTOR2I(x,y) or t.GetEnd()==p.VECTOR2I(x,y)) for t in b.GetTracks() if not isinstance(t,p.PCB_VIA))
 needs|=any(a.IsOnLayer(p.F_Cu) and a.GetNetname()=='/VIN_RAW' and a.GetPosition()==p.VECTOR2I(x,y) for ff in b.GetFootprints() for a in ff.Pads())
 if needs and not any(isinstance(t,p.PCB_VIA) and t.GetPosition()==p.VECTOR2I(x,y) for t in b.GetTracks()):via(b,(p.ToMM(x),p.ToMM(y)),'/VIN_RAW')
p.ZONE_FILLER(b).Fill(b.Zones());p.SaveBoard(str(f),b)
for _ in range(30):
 subprocess.run([str(CLI),'pcb','drc','--format','json','--schematic-parity','-o',str(report),str(f)],capture_output=True,check=True)
 d=json.loads(report.read_text(encoding='utf8'));print('DRC',len(d['violations']),'unconnected',len(d['unconnected_items']),flush=True)
 if not d['violations'] and not d['unconnected_items']:break
 remove={i['uuid'] for v in d['violations'] if v['type'] in ['track_dangling','via_dangling'] for i in v['items']}
 if not remove:break
 tree=sx.loads(f.read_text(encoding='utf8'));tree=[t for t in tree if not(tag(t) in ['segment','via'] and str(child(t,'uuid')[1]) in remove)];dump(tree,f)
 b=p.LoadBoard(str(f));p.ZONE_FILLER(b).Fill(b.Zones());p.SaveBoard(str(f),b)
