import math
import sexpdata as sx
from build_design import ROOT,tag,child,prop
d=sx.loads((ROOT/'mainboard/ed103tc2-main-v1.kicad_sch').read_text(encoding='utf-8'))
libs={str(x[1]):x for x in child(d,'lib_symbols') if tag(x)=='symbol'}
for sym in d:
    if tag(sym)!='symbol' or prop(sym,'Reference') not in ['Q1','D7','U9','JP1']:continue
    ref=prop(sym,'Reference');a=child(sym,'at');ang=math.radians(a[3]);lib=libs[str(child(sym,'lib_id')[1])]
    for sub in lib:
        if tag(sub)!='symbol':continue
        for p in sub:
            if tag(p)!='pin':continue
            pa=child(p,'at');x=round(a[1]+pa[1]*math.cos(ang)-pa[2]*math.sin(ang),4);y=round(a[2]-pa[1]*math.sin(ang)-pa[2]*math.cos(ang),4)
            ws=[child(w,'pts')[1:] for w in d if tag(w)=='wire' and any(abs(q[1]-x)<.001 and abs(q[2]-y)<.001 for q in child(w,'pts')[1:])]
            print(ref,child(p,'number')[1],(x,y),ws)
print('VIN labels',[(x[1],child(x,'at')) for x in d if tag(x) in ['label','global_label'] and str(x[1])=='VIN'])
