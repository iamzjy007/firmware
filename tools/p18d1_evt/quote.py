"""Check a filled copy against the S BOM. Costs are CNY per board."""
from pathlib import Path
from decimal import Decimal as D
from datetime import date
import csv
import sys

BASE=Path(__file__).resolve().parents[2]/'pcb'/'P18D'

def quote(rows, reference, column):
    expected={r['位号']:r for r in reference}
    if len(expected)!=161 or len(rows)!=len(expected) or set(expected)!={r['位号'] for r in rows}:
        raise ValueError('missing, extra or duplicate group')
    amounts=[]
    missing=[]
    for row in rows:
        ref=row['位号']
        original=expected[ref]
        if any(row[k]!=original[k] for k in list(original)[:9]):
            raise ValueError('BOM changed '+ref)
        if not all((row[k] or '').strip() for k in (column,'报价来源','报价日期')):
            missing.append(ref)
            continue
        date.fromisoformat(row['报价日期'])
        p=D(row[column])
        if not p.is_finite() or p<=0:
            raise ValueError('invalid price '+ref)
        amounts.append((p*int(original['S单板']),ref))
    return sum((v for v,_ in amounts),D(0)),missing,sorted(amounts,reverse=True)

def read(path):
    with Path(path).open(encoding='utf-8-sig',newline='') as f:
        return list(csv.DictReader(f))

if __name__=='__main__':
    reference=read(BASE/'首件准备'/'普通版询价空表.csv')
    rows=read(sys.argv[1])
    incomplete=False
    for col in ('百板单价','千板单价'):
        total,missing,ranking=quote(rows,reference,col)
        print(col,'missing',len(missing))
        if missing:
            incomplete=True
            print('INCOMPLETE. No budget decision.')
            continue
        print('S net',total,'delta from CNY 150',total-150,'2% scenario',total*D('1.02'))
        print('top contributors',ranking[:10])
    sys.exit(int(incomplete))
