from spice import run
import csv,itertools,numpy as np
from pathlib import Path
o=Path('../evidence')
rows=[]
for r,c,t in itertools.product([4700,3300,2200],[50,75,100,125,150,155,160,180,200],[-.01,.01]):
 # far end of an assumed 1 ohm route with four equal shunt loads
 s=f"""SCL pullup
V1 v 0 3.419
R1 v n0 {r*(1+t)}
Vg g 0 PULSE(3.3 0 1u 1n 1n 6u 12u)
S1 n4 0 g 0 swx
.model swx SW(Ron=130 Roff=1e10 Vt=1.65 Vh=0.1)
"""
 for i in range(4):s+=f'Rw{i} n{i} n{i+1} .25\nC{i} n{i+1} 0 {c/4}p\n'
 s+='.tran 1n 6u\n.end'
 x,y=run(s,['time','n4'])
 def cross(q):return np.interp(q*3.419,y,x)*1e9
 tr=cross(.7)-cross(.3);rows.append([r,c,t,round(tr,2),round(y[0],4),tr<=300 and y[0]<=.4])
assert all(i[-1] for i in rows if i[0]==2200 and i[1]<=150)
print([i for i in rows if i[1] in (150,160) and i[2]>.0])
with (o/'I2C.csv').open('w',newline='')as f:csv.writer(f).writerows([['ohm','assumed_pF','tolerance','rise_ns','low_V','fast_mode_screen']]+rows)
r=[]
for a,b,thr,bias in itertools.product([93.1*.9995,93.1*1.0005],[9.995,10.005],[.3952,.4048],[-30,30]):
 trip=thr*(1+a/b)+bias*a*1e-6
 for target,delta,extra in itertools.product([3.984,4.016,4.208],[-.030,.030],[0,.020,.050]):
  margin=trip-target-delta-extra
  r.append([a,b,thr,bias,target,delta,extra,round(trip,6),round(margin,6),margin>0])
print([(v,min(x[-2]for x in r if x[4]==v))for v in [3.984,4.016,4.208]])
assert all(x[-1]for x in r if x[4]==3.984)
with (o/'OVP.csv').open('w',newline='')as f:csv.writer(f).writerows([['R582_k','R583_k','threshold_V','bias_nA','target_V','assumed_error_V','assumed_extra_V','trip_V','margin_V','screen']]+r)
