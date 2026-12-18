from pathlib import Path
from collections import Counter
import json,csv,os,math,zipfile,itertools,hashlib
out=Path(os.environ['OUT'])
F,T,V=json.load(open('raw.json'))
def bounds(a,b,t,lo,n,hi):
 corners=[v*(1+r/s)+i*r/1e6 for r,s,v,i in itertools.product([a*(1-t),a*(1+t)],[b*(1-t),b*(1+t)],[lo,hi],[-30,30])]
 return [round(x,5)for x in [min(corners),n*(1+a/b),max(corners)]]
rows=[]
for label,a,b,t,v in [('U580 OV升',93.1,10,.0005,[.3952,.4,.4048]),('U580 OV降',93.1,10,.0005,[.366,.3725,.379]),('U580 UV降',237,32.4,.001,[.3952,.4,.4048]),('U580 UV升',237,32.4,.001,[.421,.4275,.434])]:
 rows.append([label,*bounds(a,b,t,*v)])
rows.append(['U700 FB',*[round(v*(1+562*(1+m)/97.6/(1-m)),5) for v,m in [(.495,-.001),(.5,0),(.505,.001)]]])
print(rows)
with (out/'门限.csv').open('w',encoding='utf-8-sig',newline='') as f:csv.writer(f).writerows([['功能','低角V','名义V','高角V']]+rows)
with (out/'工艺加严.csv').open('w',encoding='utf-8-sig',newline='') as f:
 w=csv.writer(f);w.writerow(['假设','报告数量非全集','独立计数'])
 for nm,x,extra in [('ring','孔环0.15',sum((d-h)/2<.149999 for _,p,h,d in V)),('line','线宽与间距0.18',sum(w<.18 for *_,w in T)),('mask','阻焊到铜0.10','')]:
  counts=Counter(o['type']for o in json.load(open(nm+'.json'))['violations']);w.writerow([x,str(counts),extra])
with zipfile.ZipFile(out/'四版交互装配核查_仅审图.zip','w',zipfile.ZIP_DEFLATED)as z:
 for p in sorted(Path('review').glob('*.html')):
  tag=p.stem[-1];s=p.read_text('utf8')
  s=s.replace('"title": "QIYE R3 EVT6 | P18D1 | UNRELEASED STUDY"', '"title": "P18D1 '+tag+' / REVIEW ONLY"').replace('"variant": ""','"variant": "'+tag+'"')
  p.write_text(s,'utf8')
  a=[x[0]for g in json.JSONDecoder().raw_decode(s.split('var pcbdata = ')[1])[0]['bom']['both']for x in g]
  b=list(csv.reader(open('build/02_装配与物料/'+tag+'_BOM.csv',encoding='utf-8-sig')))[1:]
  assert sorted(a)==sorted(r[0]for r in b)
  z.write(p,tag+'_'+str(len(a))+'_REVIEW.html')
 z.writestr('先读我.txt','P18D1 只供离线审图。浏览器打开各版本 HTML，按位号搜索。E 399、A 444、S 410、V 455。底图含留空焊盘，右侧器件清单按装配矩阵过滤，不含 TP 和 H。TH800 为外接头，C827/C890 为卧装电解。不可作为贴片坐标、下单清单或钢网依据。'.encode('utf-8-sig'))
assert zipfile.ZipFile(z.filename).testzip() is None
print('rows',len(list(csv.reader(open('build/new.csv'))))-1)
print('near',[(p[0],p[1],p[2])for p in F['C701'][6]])
for n in ['USB_P','USB_M','H_USB_P','H_USB_M']:
 print(n,[(k,p[0]) for k,f in F.items() for p in f[6]if p[1]==n])
