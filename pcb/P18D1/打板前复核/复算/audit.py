from pathlib import Path
import csv,json,os,collections,math,zipfile,warnings,re,hashlib
from gerbonara import GerberFile,ExcellonFile
import shapely as sh
from shapely.geometry import Polygon,Point,LineString,box
F,T,V=json.load(open('raw.json'))
out=Path(os.environ['OUT'])
def put(n,h,rows):
 with (out/(n+'.csv')).open('w',encoding='utf-8-sig',newline='') as f: w=csv.writer(f);w.writerow(h.split());w.writerows(rows)
def csvread(f):return list(csv.reader(open(f,encoding='utf-8-sig')))[1:]
matrix=csvread('build/02_装配与物料/装配矩阵.csv')
fil=[];paste=collections.Counter();paste_by_side={};drills=[]
for p in sorted([*Path('cam').glob('*.g*'),*Path('split').glob('*.drl')]):
 if 'job' in p.name:continue
 with warnings.catch_warnings(record=True)as ws:
  g=GerberFile.open(p) if p.suffix!='.drl' else ExcellonFile.open(p)
  if 'Paste' in p.name:
   co=collections.Counter(i.attrs.get('.C',('?',))[0] for i in g.objects);paste.update(co);paste_by_side[p.name]=co
  if p.suffix=='.drl':drills+=g.objects
  fil.append([p.name,len(g.objects),sum(type(i).__name__=='Line'for i in g.objects) if p.suffix=='.drl' else '',str([str(w.message)for w in ws])])
print(fil[-2:],len(drills))
put('CAM','layer objects slots warnings',fil)
pop=[];review=[];opens=[]
for j,tag in enumerate('EASV'):
 b=csvread('build/02_装配与物料/'+tag+'_BOM.csv')
 src=Path('review/D1_'+tag+'.html')
 data=src.read_text('utf8')
 def parse(d):return [x[0]for g in json.JSONDecoder().raw_decode(d.split('var pcbdata = ')[1])[0]['bom']['both']for x in g]
 default=parse(Path('html/'+tag+'.html').read_text('utf8'))
 a=parse(data);lookup={i[0] for i in matrix if i[j+3]=='装'}
 assert set(a)==lookup==set(x[0]for x in b) and len(a)==len(b)==len(lookup)
 missing=[i[0] for i in matrix if i[j+3]=='留空']
 for i in missing:opens.append([tag,i,F[i][1],paste[i]])
 dnp=sum(paste[i] for i in missing)
 unmatched=[]
 for k,s,foot,note,side,x,y,r in b:
  f=F[k]
  if side!=f[1][0] or math.dist([float(x),float(y)],f[2])>.001 or abs(math.remainder(float(r)-f[3],360))>.01:unmatched.append(k)
  if not paste[k]:review.append([tag,k,s,foot,note])
 print(tag,len(a),len(default),dnp,len([k for k in missing if paste[k]]),unmatched[:5])
 pop.append([tag,len(a),len(missing),len(default),len(unmatched),len([k for k in missing if paste[k]]),dnp,' '.join(unmatched)])
 data=re.sub('<title>.*?</title>','<title>P18D1 '+tag+' '+str(len(a))+' REVIEW ONLY</title>',data)
 data=data.replace('"title": "P18D','"title": "'+tag+' REVIEW ONLY P18D')
 (Path('review')/('D1_'+tag+'.html')).write_text(data,'utf8')
put('装配核对','版本 实装 留空 首次导出位号 位置差异 留空有开窗位号 开窗图元 位置差异位号',pop)
put('留空与钢网','版本 位号 面 默认锡膏图元数',opens)
put('无锡膏工序','版本 位号 物料 封装 工序',review)
print('hand',sorted(set(i[1]for i in review)))
geom=json.load(open('build/extracted.json'))
gnd={l:sh.union_all([Polygon(p[0],p[1:]).buffer(0)for n,s,polys in geom['fills']if n=='GND' and s==l for p in polys]) for l in 'GP'}
vg=[p for n,p,*_ in V if n=='GND']
netrows=[];rows=[]
for n in sorted(set(n for n,*_ in T)):
 seg=[(h,LineString([a,b]),w)for m,h,a,b,w in T if m==n]
 vias=[(xy,min(math.dist(xy,p)for p in vg))for m,xy,*_ in V if m==n]
 if not seg:continue
 def rnd(x):return round(x,4)
 def non(h,l):return rnd(sum(s.difference(gnd[l]).length for layer,s,w in seg if layer==h))
 netrows.append([n,rnd(sum(s.length for h,s,w in seg)),min(w for h,s,w in seg),len(vias),non('F.Cu','G'),non('B.Cu','P'),rnd(max((d for p,d in vias),default=0))])
 for xy,d in vias:rows.append([n,*xy,rnd(d)])
put('铜线筛查','网络 分支合计mm 最小线宽mm 过孔 F下无连续GND铺铜投影mm B下无连续GND铺铜投影mm 最远换层到最近地孔mm',netrows)
put('换层与地孔','网络 X Y 最近地孔直距mm',rows)
print([v for v in netrows if v[0] in ('USB_P','USB_M','H_USB_M','H_USB_P','SD_CS','SD_CLK','SD_MISO','SD_MOSI','VDD_PANEL','EP_D10','H_D14','H_D10','SDA','SCL')])
esd=[]
for k in ['D710','D711','D712','D713','D714','D715']:
 pads=F[k][6];p=next(i[2]for i in pads if i[1]=='GND')
 for i,n,xy,*_ in pads:
  if n=='GND':continue
  src='F610' if k=='D712' else 'J1' if k in ('D710','D711')else 'J9'
  a=[p[2]for p in F[src][6] if p[1]==n]
  esd.append([k,n,src,F[k][1],round(min(math.dist(xy,x)for x in a),3),round(min(math.dist(p,x)for x in vg),3)])
print(esd)
put('ESD','器件 网络 起点 面 起点焊盘到保护脚最近直距mm 地脚到最近地过孔直距mm',esd)
# conservative rectangular pad bounds, not exact mask shapes
near=[];stack=[]
for r,i,n,z,x,y,l,t,u,b,h,dh,k,rnd in geom['pads']:
 if h or not i or not n:continue
 q=box(l,t,u,b)
 for name,v,d,w in V:
  if name!=n or abs(x-v[0])>u-l+1 or abs(y-v[1])>b-t+1:continue
  g=q.distance(Point(v))-d/2
  if g<.12:near.append([r,i,n,*v,d,round(g,4)])
put('近焊盘孔','位号 引脚 网络 X Y 钻径mm 孔边到同网焊盘矩形包络mm',near)
print('near',len(near),collections.Counter(x[0] for x in near if x[-1]<0).most_common(25))
for p in Path('build/04_复核证据/装配复核').glob('*.json'):
 j=json.load(open(p));a=sum(len(s['violations'])for s in j.get('sheets',[]))+len(j.get('violations',[]));assert not a and not j.get('unconnected_items')and not j.get('schematic_parity')
 stack.append([p.name,a,len(j.get('unconnected_items',[])),len(j.get('schematic_parity',[])),j.get('date')])
put('变体规则','文件 违规 未连 图板差异 时间',stack)

