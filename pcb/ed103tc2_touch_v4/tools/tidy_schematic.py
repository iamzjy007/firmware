"""Layout-only cleanup, preserving all symbol and pin UUIDs."""
import subprocess
import sexpdata as sx
from build_design import ROOT,CLI,S,tag,child,prop,dump

for folder in ['mainboard','touchboard']:
    d=ROOT/folder;p=next(d.glob('*.kicad_sch'));tree=sx.loads(p.read_text(encoding='utf-8'))
    if folder=='touchboard':
        for a in tree:
            if tag(a)!='symbol':continue
            ref=prop(a,'Reference')
            if not ref or ref[0] not in ['H','E']:continue
            old=child(a,'at')[1:3];i=int(ref[1:])
            target=(round((10+i*32)/1.27)*1.27,round(192/1.27)*1.27) if ref[0]=='H' else (round(215/1.27)*1.27,round((50+i*20)/1.27)*1.27)
            dx,dy=target[0]-old[0],target[1]-old[1]
            if ref[0]=='E':
                for e in tree:
                    if tag(e)=='wire':
                        pts=child(e,'pts')[1:]
                        if all(abs(v[2]-old[1])<.001 and old[0]-16<v[1]<old[0]-9 for v in pts):
                            for v in pts:v[1]=round(v[1]+dx,6);v[2]=round(v[2]+dy,6)
                    if tag(e)=='label':
                        at=child(e,'at')
                        if abs(at[2]-old[1])<.001 and old[0]-16<at[1]<old[0]-9:
                            at[1]=round(at[1]+dx,6);at[2]=round(at[2]+dy,6)
            child(a,'at')[1:3]=[round(target[0],6),round(target[1],6)]
            for pr in a:
                if tag(pr)=='property':
                    at=child(pr,'at');at[1]=round(at[1]+dx,6);at[2]=round(at[2]+dy,6)
    ends=set()
    for a in tree:
        if tag(a)=='wire':
            pts=child(a,'pts')[1:]
            if len(pts)==2 and pts[1][1]<pts[0][1] and (folder=='touchboard' or pts[0][1]>435):
                ends.add(tuple(round(v,5) for v in pts[1][1:3]))
    for a in tree:
        if tag(a) in ['label','global_label']:
            at=child(a,'at')
            if tuple(round(v,5) for v in at[1:3]) in ends:
                effects=child(a,'effects');justify=child(effects,'justify')
                if justify:justify[1]=S('right')
    dump(tree,p)
    subprocess.run([str(CLI),'sch','export','netlist','--format','kicadxml','-o',str(d/'netlist.xml'),str(p)],check=True)
    subprocess.run([str(CLI),'sch','erc','--format','json','--exit-code-violations','-o',str(d/'erc.json'),str(p)],check=True)
    subprocess.run([str(CLI),'sch','export','svg','-o',str(d/'schematic-svg'),str(p)],check=True)
