from pathlib import Path
import json,sexpdata as sx,pcbnew as p
from build_design import tag,child,dump
r=Path(__file__).resolve().parents[1];f=r/'mainboard/ed103tc2-main-v1.kicad_pcb'
d=json.loads((r/'mainboard/drc-v4.json').read_text(encoding='utf8'));tree=sx.loads(f.read_text(encoding='utf8'))
copper={str(child(t,'uuid')[1]):t for t in tree if tag(t) in ['segment','via']};remove=set()
net_names={t[1]:str(t[2]) for t in tree if tag(t)=='net'}
for v in d['violations']:
 ids=[i['uuid'] for i in v['items'] if i['uuid'] in copper]
 if v['type'] in ['track_dangling','via_dangling','shorting_items','clearance','tracks_crossing','hole_clearance','hole_to_hole','holes_co_located','items_not_allowed'] and ids:
  ids.sort(key=lambda u:net_names.get(child(copper[u],'net')[1],'').startswith('/EXT'))
  if v['type']=='holes_co_located':remove.add(ids[-1])
  else:remove.add(ids[0])
tree=[t for t in tree if not (tag(t) in ['segment','via'] and str(child(t,'uuid')[1]) in remove)]
# Preserve all copper rules; hide obsolete visible component references only.
for fp in tree:
 if tag(fp)!='footprint':continue
 for q in fp:
  if tag(q)=='property' and q[1] in ['Reference','Value']:
   e=child(q,'effects')
   if e is not None and sx.Symbol('hide') not in e:e.append(sx.Symbol('hide'))
dump(tree,f);b=p.LoadBoard(str(f));p.ZONE_FILLER(b).Fill(b.Zones());p.SaveBoard(str(f),b)
print('Removed',len(remove),'conflicting/dangling copper items; connectivity must be restored')
