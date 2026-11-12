import json,pcbnew as p,sexpdata as sx
from pathlib import Path
from build_design import vec,via,tag,child,dump
r=Path(__file__).resolve().parents[1];f=r/'mainboard/ed103tc2-main-v1.kicad_pcb'
d=json.loads((r/'mainboard/drc-v4.json').read_text(encoding='utf8'))
bad={i['uuid'] for v in d['violations'] if v['type']=='silk_edge_clearance' for i in v['items']}
tree=sx.loads(f.read_text(encoding='utf8'));removed=set();seen=set();out=[]
for v in d['violations']:
 if v['type'] in ['track_dangling','via_dangling']:removed.update(i['uuid'] for i in v['items'])
for t in tree:
 u=child(t,'uuid')
 if u is not None and str(u[1]) in removed and tag(t) in ['segment','via']:continue
 if tag(t)=='via':
  key=tuple(child(t,'at')[1:3])+(child(t,'net')[1],)
  if key in seen:continue
  seen.add(key)
 if tag(t)=='footprint':
  t=[q for q in t if not (tag(q)=='fp_line' and str(child(q,'uuid')[1]) in bad)]
 out.append(t)
dump(out,f);b=p.LoadBoard(str(f))
for t in b.GetDrawings():
 if not isinstance(t,p.PCB_TEXT):continue
 name=t.GetText()
 if name=='POWER':t.SetPosition(vec(119,-3.5))
 if name=='RESET':t.SetPosition(vec(45,19.5))
 if name=='BOOT':t.SetPosition(vec(40,21.5))
 if name=='ESP\n+USB-':t.SetText('USB');t.SetPosition(vec(75,4))
 if 12.9<p.ToMM(t.GetPosition().y)<13 and 30<p.ToMM(t.GetPosition().x)<64:
  t.SetTextAngle(p.EDA_ANGLE(0,p.DEGREES_T));t.SetTextSize(vec(.6,.6));t.SetTextThickness(p.FromMM(.1))
# Carry the control signal on the back beneath the card's front keepout.
ids={i['uuid'] for v in d['violations'] if v['type']=='items_not_allowed' for i in v['items']}
for t in list(b.GetTracks()):
 if t.m_Uuid.AsString() not in ids:continue
 assert t.GetNetname()=='/VIN_RAW'
 t.SetLayer(p.B_Cu)
 for a in [t.GetStart(),t.GetEnd()]:
  if not any(isinstance(v,p.PCB_VIA) and v.GetPosition()==a for v in b.GetTracks()):via(b,(p.ToMM(a.x),p.ToMM(a.y)),t.GetNetname())
p.ZONE_FILLER(b).Fill(b.Zones());p.SaveBoard(str(f),b)
