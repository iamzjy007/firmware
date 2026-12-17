"""Screen isolated scope measurements. Never operates the board or authorizes use."""
from pathlib import Path
from decimal import Decimal as D
import csv
import sys

# ED103TC2 V1.0 sections 6.3, 6.4 and 7. Timings use the arrow endpoints in
# the specification, not software commands or PMIC power-good transitions.
bounds = {}
def limits(group, unit, pairs):
    for key, lo, hi in pairs:
        bounds[group+'.'+key] = (unit,lo,hi)

limits('on','us',[(k,v,None) for k,v in zip(
    'Tsd Tde Tep Tpv Tvd Ten Tng Tgv'.split(), [30,100,1000,100,100,0,1000,100])])
limits('off','us',[(k,v,None) for k,v in zip(
    'Tdv Tvg Tgp Tpn Tne Ted'.split(), [100,0,0,0,0,500000])])
limits('lcd','Hz',[('FR',0,85),('CKV',0,200000)])
limits('lcd','ns',[('tcy','16.67',None),('twL',500,None),('twH',500,None),
                  ('SPV_setup',100,None),('SPV_hold',100,None),('XLE_off',200,None),
                  *[(k,None,100) for k in ['CKV_rise','CKV_fall','SPV_rise','SPV_fall']]])
limits('lcd','cycle',[('XSTL_setup','0.5','0.8'),('XSTL_hold','0.5',None),('XLE_delay','10.5',None)])
# For the 16-bit bus the project applies the same 8 ns screen to the upper byte.
for k in range(16):
    limits(f'D{k}','ns',[('setup',8,None),('hold',8,None)])
limits('frame','count',[(k,v,v) for k,v in [('rows',1404),('ckv',1421),('clocks',276),
                                          ('active',234),('spv',1),('lost',0),('repeated',0)]])
fields='指标 单位 下界 上界 实测最小 实测最大 绝对不确定度 波形记录编号'.split()

def template(path):
    with path.open('x',encoding='utf-8-sig',newline='') as f:
        w=csv.writer(f,lineterminator='\n')
        w.writerow(fields)
        for key,(unit,lo,hi) in bounds.items():
            w.writerow([key,unit,lo,hi,'','','',''])

def check(rows):
    seen=set()
    problems=[]
    for row in rows:
        key=row['指标']
        if key not in bounds or key in seen:
            problems.append(key+' unknown/duplicate')
            continue
        seen.add(key)
        unit,lo,hi=bounds[key]
        if [row[x] for x in fields[1:4]]!=[unit,*['' if x is None else str(x) for x in (lo,hi)]]:
            problems.append(key+' altered limits')
        try:
            a,b,e=[D(row[x]) for x in fields[4:7]]
            if not (row[fields[-1]].strip() and all(x.is_finite() for x in (a,b,e)) and
                    0<=a<=b and e>=0):
                raise ValueError
            if unit=='count' and (e!=0 or int(a)!=a or int(b)!=b):
                raise ValueError
            if unit in ('ns','Hz','cycle') and a-e<=0:
                raise ValueError
            if (lo is not None and a-e<D(lo)) or (hi is not None and b+e>D(hi)):
                problems.append(key+' limit/uncertainty')
        except (ValueError,ArithmeticError,TypeError,AttributeError):
            problems.append(key+' invalid/incomplete')
    return problems+[k+' absent' for k in bounds if k not in seen]

if __name__=='__main__':
    if len(sys.argv)==3 and sys.argv[1]=='--template':
        template(Path(sys.argv[2]))
    else:
        with Path(sys.argv[1]).open(encoding='utf-8-sig',newline='') as f:
            problems=check(csv.DictReader(f))
        print('NUMERIC SCREEN ONLY. Hardware authorization: NONE.')
        print('issues',len(problems),*problems,sep='\n')
        sys.exit(int(bool(problems)))
