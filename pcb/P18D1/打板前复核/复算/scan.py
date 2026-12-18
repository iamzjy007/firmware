import pcbnew as k, json,csv,collections,math
b=k.LoadBoard('work/verify_E/P18D.kicad_pcb')
def xy(p):return [round(p.x/1e6,6),round(p.y/1e6,6)]
def layer(i):return b.GetLayerName(i)
F={}
for f in b.GetFootprints():
 F[f.GetReference()]=[f.GetValue(),layer(f.GetLayer()),xy(f.GetPosition()),f.GetOrientationDegrees(),f.IsDNP(),f.Reference().IsVisible(),[[p.GetNumber(),p.GetNetname(),xy(p.GetPosition()),xy(p.GetSize()),p.GetOrientationDegrees(),[layer(i) for i in p.GetLayerSet().Seq()],int(p.GetShape())]for p in f.Pads()]]
T=[];V=[]
for a in b.GetTracks():
 if isinstance(a,k.PCB_VIA):V.append([a.GetNetname(),xy(a.GetPosition()),a.GetDrillValue()/1e6,a.GetWidth(k.F_Cu)/1e6])
 else:T.append([a.GetNetname(),layer(a.GetLayer()),xy(a.GetStart()),xy(a.GetEnd()),a.GetWidth()/1e6])
json.dump([F,T,V],open('raw.json','w'))
print(len(F),len(T),len(V),sum(f[4] for f in F.values()),sum(f[5]for f in F.values()),collections.Counter((d,w)for n,p,d,w in V))
for k,f in sorted(F.items()):
 if k in 'J1 J9 U8 U11 U610 U700 U16 J80 J18 U6 L700 L80 L800 L801 F610'.split() or k.startswith(('D71','R61','R70','C70','C61')) or k in ['C80','C81','C82','C83','C84']:print(k,*f[:3],','.join(p[1] for p in f[6]) if len(f[6])<=5 else '')

