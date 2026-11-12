"""Assembly and manufacturing metadata; no connectivity/geometric changes."""
import json
import sexpdata as sx
from build_design import ROOT,tag,child,prop,S,dump

for folder in ['mainboard','touchboard']:
    d=ROOT/folder
    p=next(d.glob('*.kicad_sch'));s=sx.loads(p.read_text(encoding='utf-8'))
    refs=['J5'] if folder=='mainboard' else ['E1','E2','E3','E4','E5']
    for a in s:
        if tag(a)=='symbol' and prop(a,'Reference') in refs:
            child(a,'in_bom')[1]=S('yes' if folder=='mainboard' else 'no')
    dump(s,p)
    # Attribute-only edits preserve the checked tracks and filled copper.
    for p in [next(d.glob('*.kicad_pcb')),*[d/'ED103.pretty'/(r+'.kicad_mod') for r in refs]]:
        tree=sx.loads(p.read_text(encoding='utf-8'))
        footprints=[tree] if tag(tree)=='footprint' else [a for a in tree if tag(a)=='footprint']
        for f in footprints:
            ref=next((a[2] for a in f if tag(a)=='property' and a[1]=='Reference'),None)
            if ref is None:ref=next((a[2] for a in f if tag(a)=='fp_text' and str(a[1])=='reference'),None)
            # Library Reference fields may still contain the original instance
            # reference; footprint names are reference-specific as a fallback.
            if ref not in refs and str(f[1]) not in refs:continue
            attr=child(f,'attr')
            if attr is None:attr=[S('attr')];f.append(attr)
            if folder=='mainboard':
                attr[:]=[a for a in attr if str(a)!='exclude_from_bom']
            else:
                for a in ['exclude_from_bom','exclude_from_pos_files']:
                    if S(a) not in attr:attr.append(S(a))
        dump(tree,p)
    p=next(d.glob('*.kicad_pro'));project=json.loads(p.read_text(encoding='utf-8'))
    rules=project['board']['design_settings']['rules']
    rules['min_clearance']=.16
    rules['min_copper_edge_clearance']=.2
    p.write_text(json.dumps(project,indent=2),encoding='utf-8')
