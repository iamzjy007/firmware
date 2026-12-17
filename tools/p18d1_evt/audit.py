"""Rebuild review files from archived KiCad sources. No device access."""
import csv
import hashlib
import io
import json
import zipfile
import xml.etree.ElementTree as ET
from collections import Counter, defaultdict
from pathlib import Path
import sexpdata as sx

HERE = Path(__file__).resolve().parent
BASE = HERE.parents[1] / 'pcb' / 'P18D'
OUT = BASE / '首件准备'


def require(ok, msg):
    if not ok:
        raise ValueError(msg)


def emit(name, header, rows):
    # Quotation input belongs in a separate file. Never overwrite a filled sheet.
    with (OUT / name).open('w', encoding='utf-8-sig', newline='') as f:
        w = csv.writer(f, lineterminator='\n')
        w.writerow(header.split())
        w.writerows(rows)


def items(node, tag):
    return [i for i in node[1:] if isinstance(i, list) and str(i[0]) == tag]


def field(node, tag, default=None):
    return next((i[1:] for i in items(node, tag)), default)


def table(z, name):
    return [r for r in csv.reader(io.StringIO(z.read(name).decode('utf-8-sig'))) if r]


def inspect(z):
    for line in z.read('SHA256SUMS.txt').decode('utf-8-sig').splitlines():
        if line.strip():
            h, name = line.split('  ', 1)
            require(hashlib.sha256(z.read(name)).hexdigest() == h, name)
    board = sx.loads(z.read('P18D/P18D.kicad_pcb').decode('utf-8-sig'))
    require(field(items(board,'title_block')[0], 'rev') == ['P18D1'], 'revision')
    stack = [i[1] for i in field(board, 'layers') if str(i[1]).endswith('.Cu')]
    require(len(stack) == 4 and field(items(board,'general')[0], 'thickness') == [1.6], 'stack')
    loc, pins = {}, {}
    for f in items(board, 'footprint'):
        props = {p[1]:p[2] for p in items(f, 'property')}
        ref = props['Reference']
        require(ref not in loc, ref)
        xy = field(f, 'at')
        loc[ref] = [field(f,'layer')[0][0], *xy[:2], xy[2] if len(xy)>2 else 0]
        for p in items(f, 'pad'):
            net = field(p, 'net')
            if net and p[1]:
                k = ref, str(p[1])
                require(pins.setdefault(k, net[1]) == net[1], k)
    xml = ET.fromstring(z.read('04_复核证据/P18D.xml'))
    raw = {(p.get('ref'), p.get('pin')):(n.get('name'),p.get('pinfunction',''))
           for n in xml.findall('nets/net') for p in n.findall('node')}
    diff = [(k, pins.get(k),raw.get(k)) for k in set(pins)|set(raw)
            if pins.get(k)!=raw.get(k,(None,))[0]]
    require(not diff, ('pad mismatch',len(diff), diff[:6]))
    opts = {}
    matrix = {r[0]:r for r in table(z,'02_装配与物料/装配矩阵.csv')[1:]}
    for i,variant in enumerate('EASV',3):
        rows = table(z,'02_装配与物料/'+variant+'_BOM.csv')[1:]
        fitted = {r[0]:r for r in rows}
        require(len(fitted)==len(rows) and set(fitted)=={r for r in matrix if matrix[r][i]=='装'},variant)
        opts[variant] = fitted
        for ref, row in fitted.items():
            side,x,y,a=loc[ref]
            require(row[1:3]==matrix[ref][1:3] and side==row[4] and
                    max(abs(x-float(row[5])),abs(y-float(row[6])),abs((a-float(row[7])+180)%360-180))<0.0001, (ref,row,loc[ref]))
    require([len(x) for x in opts.values()]==[399,444,410,455], 'population')
    require(set(opts['S'])-set(opts['E']) == set('C827 C890 F600 Q632 R869 R930 R931 R932 R933 R934 U6'.split())
            and not set(opts['E'])-set(opts['S']), 'isolation')
    for key in ['master']+['装配复核/'+o for o in opts]:
        for kind in ['erc','drc']:
            rep=json.loads(z.read('04_复核证据/'+key+'_'+kind+'.json'))
            if kind=='erc':
                require(rep['sheets'] and not any(s['violations'] for s in rep['sheets']), key)
            else:
                require(not any(rep[k] for k in ('violations','unconnected_items','schematic_parity')), key)
    print(len(loc),'footprints',len(pins),'pins',len(items(board,'via')),'vias',len(matrix),'matrix')
    return board,loc,raw,opts,matrix


def routes(raw, opts, loc, matrix):
    def net(ref, pin):
        return raw[ref,str(pin)][0]

    def only(ref, name):
        p, = [p for (r,p),(n,_) in raw.items() if r==ref and n==name]
        return int(p)

    signals = ('VGL NC VGH NC VDD MODE CKV SPV VSS VCOM VDD VSS XCL '
               'D0 D1 D2 D3 D4 D5 D6 D7 VSS D8 D9 D10 D11 D12 D13 D14 D15 '
               'XSTL XLE XOE TEST NC VPOS NC VNEG NC BORDER').split()
    direct = dict(VDD='VDD_PANEL',TEST='VDD_PANEL',VSS='GND',BORDER='EP_VCOM',XOE='EP_OE')
    panel, gpio = [], {}
    for p, sig in enumerate(signals,1):
        n,label = raw['U6',str(p)]
        require(label==sig and (n.startswith('unconnected-') if sig=='NC' else
                               n==direct.get(sig,'EP_'+sig)), (p,sig,n))
        route = ['','','','']
        if sig in ('XCL','XSTL','XLE','CKV','SPV','MODE') or sig.startswith('D'):
            b = 'B_'+sig
            r, = [r for (r,k),(v,_) in raw.items() if r.startswith('R') and v==b]
            require(net(r,1)==b and net(r,2)==n and matrix[r][1]=='22R',r)
            buf, = [r for (r,k),(v,_) in raw.items() if r.startswith('U') and v==b]
            out = only(buf,b)
            a = 20-out
            src = 'MODE_REQ' if sig=='MODE' else 'H_'+sig
            require(net(buf,a)==src and net(buf,1)=='VDD_PANEL' and net(buf,19)=='BUS_OFF',buf)
            chip='U2' if sig=='MODE' else 'U8'
            k=only(chip,src)
            require(r in opts['E'] and buf in opts['E'],r)
            route=[f'{chip}.{k} {raw[chip,str(k)][1]}',f'{buf}.{a}',f'{buf}.{out}',r]
            if chip=='U8':
                gpio[sig]=int(raw[chip,str(k)][1][2:])
        if sig=='XOE':
            route=['U2.13 OE_REQ','U583.2 + U583.1 OE_AUTH','U583.4','TP731']
            require([net('U583',i) for i in (2,1,4)]==['OE_REQ','OE_AUTH',n] and net('TP731',1)==n,sig)
        panel.append([p,sig,n,*route,'待实测' if sig!='NC' else '核悬空'])
    require(len(gpio)==len(set(gpio.values()))==21,'LCD bus')
    emit('U6逐线复核.csv','U6焊盘 信号 屏侧网络 起点 缓冲输入 缓冲输出 串阻或测试点 实板状态',panel)
    for ref,pins in {'U16':{22:'VN_BASE',49:'VN_BASE'},'U11':{25:'GND',9:'CHG_CE_N',11:'NTC_IN'},
                     'J80':{1:'PACK_RAW',2:'NTC_IN',3:'GND'},'Q632':{1:'BAT_OV_OK',2:'GND',3:'CE_SERIES'},
                     'Q590':{1:'CE_GATE',2:'CE_SERIES',3:'CHG_CE_N'},'U8':{16:'H_D7',39:'K6'},
                     'U2':{13:'OE_REQ',14:'MODE_REQ',15:'BANK_EN'},'U17':{19:'CH_SESSION'},
                     'J18':{1:'AUD_SYS',2:'AUDIO_3V3',3:'GND'}}.items():
        for p,v in pins.items():
            require(net(ref,p)==v,(ref,p))
    keys=[]
    for k in range(1,8):
        j=f'J{10+k}'
        src='U8' if k==6 else 'U2'
        pin=only(src,f'K{k}')
        require([net(j,p) for p in (1,2,3)]==[f'VK{k}','GND',f'RAW{k}'],j)
        require(set([net('R'+str(520+k),p) for p in (1,2)])=={f'K{k}',f'RAW{k}'},j)
        require({net('R'+str(510+k),p) for p in (1,2)}==
                {f'VK{k}', 'AON_3V3' if k==6 else 'KEY_BANK'},j)
        keys.append([k,j,*loc[j],f'VK{k}','GND',f'RAW{k}',f'{src}.{pin}',raw[src,str(pin)][1],
                     '仅此键唤醒' if k==6 else 'BANK_EN','待实测'])
    require('J18' not in opts['S'] and 'J18' not in opts['E'],'connector isolation')
    emit('七键线束.csv','键 座 板面 X Y 角度 针1 针2 针3 接收端 功能 供电或唤醒 装配状态',keys)
    emit('隔离版留空.csv','位号 规格 面 X Y 角度 网络 隔离版 普通目标 实板复核',
         [[r,matrix[r][1],*loc[r],'/'.join(sorted({n for (ref,p),(n,_) in raw.items() if ref==r})),
           '留空','装','待查'] for r in sorted(set(opts['S'])-set(opts['E']))])
    emit('主控与扩展器.csv','器件 引脚 功能 网络 E装配 S装配',
         [[r,p,f,n,matrix[r][3],matrix[r][5]] for (r,p),(n,f) in sorted(raw.items())
          if r in ('U8','U2','U17','U11','U16','U570','U790')])
    emit('测试点.csv','位号 网络 板面 KiCad_X KiCad_Y 角度',
         [[r,n,*loc[r]] for (r,p),(n,_) in sorted(raw.items()) if r.startswith('TP')])
    # Generate logical signal names, not the LCD_CAM FIFO byte ordering.
    definitions = ['// Generated by audit.py from P18D1. No GPIO configuration.',
                   '#pragma once', 'enum {']
    for (r,p),(n,f) in sorted(raw.items()):
        if r=='U8' and f.startswith('IO') and f[2:].isdigit() and not n.startswith('unconnected'):
            definitions.append(f'    P18_GPIO_{n} = {f[2:]},')
        if r in ('U2','U17') and len(f)==3 and f[0]=='P' and f[1:].isdigit():
            definitions.append(f'    P18_{r}_{n} = 1u << {8*int(f[1])+int(f[2])},')
    definitions += ['};','']
    (HERE/'pins.h').write_text('\n'.join(definitions), encoding='utf-8')
    for r in ('Q601','Q602'):
        require(all(net(r,i)==('PACK_F' if r=='Q601' else 'BAT_PROT') for i in range(1,4)) and
                net(r,4)=='PAIR_G' and all(net(r,i)=='PAIR_S' for i in range(5,10)),r)
    for r, pair in {'R592':{'SYS','CHG_CE_N'}, 'F600':{'PACK_F','PACK_RAW'},
                    'R869':{'WAKE_DRV','T_WAKE'}, 'R930':{'COM_OUT','EP_VCOM'},
                    'R931':{'GH_PASS','EP_VGH'}, 'R932':{'P_PASS','EP_VPOS'},
                    'R933':{'N_PASS','EP_VNEG'}, 'R934':{'GL_OUT','EP_VGL'}}.items():
        require({net(r,p) for p in (1,2)}==pair, r)
    require(net('U2',10)=='AUX_IN' and net('U592',3)=='AUX_IN' and
            net('U17',19)=='CH_SESSION' and net('U592',6)=='CH_SESSION' and
            net('U591',1)=='GPIO38_CLK' and net('U595',5)=='CE_GATE','arm chain')
    require('U790' not in opts['S'] and 'U790' not in opts['E'],'ADC variant')
    return gpio


def costs(matrix, opts):
    groups=defaultdict(list)
    for r in opts['S']:
        row=matrix[r]
        groups[row[1],row[2],row[7]].append(r)
    entries=[]
    for (part,package,note),refs in sorted(groups.items()):
        n=len(refs)
        e=sum(r in opts['E'] for r in refs)
        entries.append([' '.join(sorted(refs)),part,package,note,e,n,5*e,n*100,n*1000,'','','',''])
    require(sum(r[4] for r in entries)==399 and sum(r[5] for r in entries)==410,'quantity')
    emit('普通版询价空表.csv','位号 型号 封装 限定 E单板 S单板 E五板 S百板 S千板 百板单价 千板单价 报价来源 报价日期', entries)
    print(len(entries),'RFQ groups')


def timing(z):
    base=BASE/'P18D_ED103TC2_驱动复核'
    def rows(name):
        with (base/name).open(encoding='utf-8-sig') as f:
            return list(csv.DictReader(f))
    bands=rows('phase_count.csv')
    checks=rows('wave_check.csv')
    require(len(bands)==14 and len(checks)==112,'waveform metadata')
    idx={(int(r['ModeID']),int(r['BandIndex'])):r for r in checks}
    timing=[]
    for i,r in enumerate(bands):
        if i:
            require(bands[i-1]['to_C']==r['from_C'],'temperature gap')
        for mode in range(8):
            count=int(r[f'mode_{mode}'])
            q=idx[mode,i]
            require(count==int(q['Phases']) and int(q['TableBytes'])==64*count,'phases')
            timing.append([i,r['from_C'],r['to_C'],mode,count,round(count*1000/84.99,3),
                           round(count*11.824925,3),round(count*11.95465,3),
                           q['ActiveSourceCodes'],q['ActiveTargetCodes'],'估算，屏批次和容差未核'])
    emit('波形时长预算.csv','档 起始℃ 结束℃ 模式 相位数 参考84.99毫秒 V6平均外推毫秒 V6最慢外推毫秒 源码范围 目标码范围 状态',timing)
    skew=table(z,'05_复测/skew.csv')[1:]
    critical=[r for r in skew if float(r[1])==12.5 and float(r[3])==0 and min(map(float,r[4:6]))<0]
    print('short pulse risk, modeled only:',','.join(r[0] for r in critical))
    emit('短半周期复测.csv','信号 半周期ns 芯片间差ns 其他偏差ns 建立余量ns 保持余量ns 状态',
         [r+['模型待测'] for r in critical])


def dfm(board,loc,opts,matrix):
    import math
    fps={dict((p[1],p[2]) for p in items(f,'property'))['Reference']:f
         for f in items(board,'footprint')}
    def geom(pad):
        x,y=field(pad,'at')[:2]
        a,b=field(pad,'size')
        r=min(a,b)*field(pad,'roundrect_rratio',[0])[0]
        return x,y,a,b,r

    def distance(x,y,p):
        px,py,a,b,r=geom(p)
        dx,dy=abs(x-px)-a/2+r,abs(y-py)-b/2+r
        return math.hypot(max(0,dx),max(0,dy))+min(max(dx,dy),0)-r

    def area(p):
        _,_,a,b,r=geom(p)
        return a*b-(4-math.pi)*r*r

    paste=[]
    for ref,num in [('U11','25'),('U16','49'),('Q601','9'),('Q602','9'),('U570','9')]:
        pads=items(fps[ref],'pad')
        ep,=[p for p in pads if p[1]==num]
        windows=[p for p in pads if field(p,'layers')==['F.Paste'] and
                 distance(*field(p,'at')[:2],ep)<0]
        side,x,y,ang=loc[ref]
        require(side=='F' and ang in (0,180),'pad orientation')
        sign=1 if ang==0 else -1
        clear=[]
        for via in items(board,'via'):
            vx,vy=field(via,'at')
            dx,dy=sign*(vx-x),sign*(vy-y)
            if distance(dx,dy,ep)<=0:
                require(field(via,'net')[0]==field(ep,'net')[0],ref+' via net')
                clear.append(min(distance(dx,dy,p) for p in windows)-field(via,'drill')[0]/2)
        paste.append([ref,num,field(ep,'net')[1],round(area(ep),4),len(windows),
                      round(sum(map(area,windows))/area(ep)*100,2),len(clear),
                      round(min(clear),4) if clear else '无孔','待钢网厂复核'])
    emit('底焊盘与钢网.csv','器件 焊盘 网络 铜面积mm2 钢网窗口数 名义开口率百分比 焊盘内过孔数 孔边至开口最小mm 状态',paste)
    holes=[]
    for ref in ('J1','J9','SW3','H1','H2','H3','H4'):
        for pad in items(fps[ref],'pad'):
            drill=field(pad,'drill')
            if not drill:
                continue
            dx,dy=field(pad,'at')[:2]
            side,x,y,a=loc[ref]
            theta=math.radians(a)
            holes.append([ref,str(pad[2]),pad[1],round(x+dx*math.cos(theta)+dy*math.sin(theta),5),
                           round(y-dx*math.sin(theta)+dy*math.cos(theta),5),
                           'x'.join(map(str,drill[-2:])),'待验针规及实配'])
    require(len(holes)==14,'hole count')
    emit('定位孔与长孔.csv','器件 类型 编号 KiCad_X KiCad_Y 名义钻孔mm 状态',holes)
    for variant in 'ES':
        emit(variant+'_装配复核.csv','位号 型号 封装 工序 面 X Y 角度 实板状态',
             [row+['待查'] for row in opts[variant].values()])
    emit('E全部留空.csv','位号 型号 S装配 V装配 面 X Y 角度 实板复核',
         [[ref,row[1],row[5],row[6],*loc[ref],'待查'] for ref,row in matrix.items() if row[3]=='留空'])
    print('DFM',paste)

def main():
    OUT.mkdir(exist_ok=True)
    for line in (BASE/'SHA256SUMS.txt').read_text(encoding='utf-8-sig').splitlines():
        h,name = line.split('  ',1)
        with (BASE/name).open('rb') as f:
            require(hashlib.file_digest(f,'sha256').hexdigest()==h,name)
    with zipfile.ZipFile(next(BASE.glob('P18D1_*.zip'))) as z:
        board,loc,raw,opts,matrix=inspect(z)
        routes(raw,opts,loc,matrix)
        costs(matrix,opts)
        timing(z)
        dfm(board,loc,opts,matrix)


if __name__ == '__main__':
    main()
