from pathlib import Path
import sexpdata as sx,pcbnew as p
from build_design import tag,child,dump,vec
r=Path(__file__).resolve().parents[1];f=r/'mainboard/ed103tc2-main-v1.kicad_pcb'
tree=sx.loads(f.read_text(encoding='utf8'));base=sx.loads((r/'baseline_interface_v3.kicad_pcb').read_text(encoding='utf8'))
names={t[1]:str(t[2]) for t in tree if tag(t)=='net'};codes={v:k for k,v in names.items()};bn={t[1]:str(t[2]) for t in base if tag(t)=='net'}
selected={'/EXT'+str(i) for i in range(1,9)}
tree=[t for t in tree if not (tag(t) in ['segment','via'] and names.get(child(t,'net')[1]) in selected)]
for t in base:
 if tag(t) in ['segment','via'] and bn.get(child(t,'net')[1]) in selected:
  child(t,'net')[1]=codes[bn[child(t,'net')[1]]];tree.append(t)
dump(tree,f);b=p.LoadBoard(str(f));b.FindFootprintByReference('SW2').SetPosition(vec(40,18));p.ZONE_FILLER(b).Fill(b.Zones());p.SaveBoard(str(f),b)
