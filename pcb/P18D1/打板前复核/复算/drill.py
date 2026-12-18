from gerbonara import ExcellonFile,GerberFile
from pathlib import Path
import os,json,csv,math,collections
out=Path(os.environ['OUT'])
data=json.load(open('build/extracted.json'))
F,T,V=json.load(open('raw.json'))
def key(t,x,y,d,w):return (t,*[round(i,4)for i in (x,y,d,w)])
a=collections.Counter(key('PTH',x,y,h,h) for _,x,y,d,h in data['vias'])
for r,i,n,z,x,y,l,t,u,b,h,dh,k,rnd in data['pads']:
 if h:a[key('PTH' if i else 'NPTH',x,y,min(h,dh),max(h,dh))]+=1
b=collections.Counter()
for tag in ['PTH','NPTH']:
 for item in ExcellonFile.open('split/P18D-'+tag+'.drl').objects:
  d=item.aperture.diameter
  if hasattr(item,'x'):x,y,w=item.x,item.y,d
  else:x,y,w=(item.x1+item.x2)/2,(item.y1+item.y2)/2,d+math.hypot(item.x1-item.x2,item.y1-item.y2)
  b[key(tag,x,-y,d,w)]+=1
print('CAD-only', (a-b).most_common(3),'CAM-only',(b-a).most_common(3))

with (out/'钻孔比对.csv').open('w',encoding='utf-8-sig',newline='')as f:
 w=csv.writer(f);w.writerow(['类型','PCB_X','PCB_Y','孔径mm','含圆端长度mm','CAM_X','CAM_Y','偏差mm'])
 for k in sorted(a.elements()):
  other=k if b[k] else min((v for v in b if b[v] and v[0]==k[0] and v[3:]==k[3:]),key=lambda v:math.dist(k[1:3],v[1:3]))
  err=math.dist(k[1:3],other[1:3]);assert err<.00051
  w.writerow([*k,*other[1:3],round(err,6)]);b[other]-=1
assert sum(b.values())==0 and sum(a.values())==1064
for k in ('U11','U16','C700','C701','C702','U6','J1','Q601','Q602'):
 pads=[o for o in GerberFile.open('cam/P18D-F_Paste.gtp').objects if o.attrs.get('.C')==(k,)]
 print(k,len(pads))
