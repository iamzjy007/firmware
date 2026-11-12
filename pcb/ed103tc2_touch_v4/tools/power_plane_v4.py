from pathlib import Path
import json,sexpdata as sx,pcbnew as p
from build_design import tag,child,dump,vec
from route_design import plane
r=Path(__file__).resolve().parents[1];f=r/'mainboard/ed103tc2-main-v1.kicad_pcb'
d=json.loads((r/'mainboard/drc-v4.json').read_text(encoding='utf8'));remove={i['uuid'] for v in d['violations'] if v['type']=='track_dangling' for i in v['items']}
tree=sx.loads(f.read_text(encoding='utf8'));tree=[t for t in tree if not (tag(t)=='segment' and str(child(t,'uuid')[1]) in remove)];dump(tree,f)
b=p.LoadBoard(str(f));old=vec(113,-6.3);new=vec(113,-5)
for t in b.GetTracks():
 if t.GetNetname()!='/VIN_RAW':continue
 if isinstance(t,p.PCB_VIA):
  if t.GetPosition()==old:t.SetPosition(new)
 else:
  if t.GetStart()==old:t.SetStart(new)
  if t.GetEnd()==old:t.SetEnd(new)
# Dedicated outer-layer 5V distribution, supplementing thin signal-route remnants.
plane(b,'VBUS',p.B_Cu,[(70,-4),(79,-4),(79,1),(40,35),(29,35),(29,26),(68,0)])
p.ZONE_FILLER(b).Fill(b.Zones());p.SaveBoard(str(f),b)
