from concurrent.futures import ThreadPoolExecutor
import os,sys,subprocess,json,csv,itertools
from pathlib import Path
dir=Path(__file__).resolve().parent
def calc(k):
 args=[sys.executable,'-c',"""import sys,itertools,json
exec(open('edges.py',encoding='utf8').read().split('rows=[]')[0])
z,c,r=map(int,sys.argv[1:]);rows=[]
for driver,tr in itertools.product([15,30],[.8,2]):
 ref=trace('XCL',z,c,r,driver,tr)
 for s in ['XCL','D0','D9','D10','D12','D14','D15','XLE','XSTL']:
  a=ref if s=='XCL' else trace(s,z,c,r,driver,tr)
  rows.append([s,z,c,driver,tr,r,*[round(float(v),4)for v in a+[a[0]-ref[0]]]])
print(json.dumps(rows))""",*map(str,k)]
 p=subprocess.run(args,cwd=dir,capture_output=True,check=True,timeout=45)
 return json.loads(p.stdout)
with ThreadPoolExecutor(3)as e:
 rows=sum(e.map(calc,itertools.product([45,60],[8,20,40],[15,22,33])),[])
o=Path(os.environ['BASE_Q'])/'out'
with (o/'edge_batched.csv').open('w',encoding='utf-8-sig',newline='')as f:csv.writer(f).writerows([['net','Z_ohm','assumed_pF','Ron','input_edge_ns','series_ohm','t50_ns','rise10_90_ns','fall50_ns','peak_over_V','peak_under_V','delta50_XCL_ns']]+rows)
print('count',len(rows))
for r in [15,22,33]:
 g=[q for q in rows if q[5]==r]
 print('series, worst rise and unclamped excess',r,max(x[7] for x in g),max(x[9] for x in g))
 for s in ['D12','XSTL']:
  print(s,'max matched delta ns',max(x[-1]for x in g if x[0]==s))


