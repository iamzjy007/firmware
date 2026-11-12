"""V3: physical system OFF, USB charging retained, powered-off UART isolation.

Use the KiCad 9 bundled Python. Starts from the checked V2, not the V1 generator.
"""
import copy,math,json,xml.etree.ElementTree as ET
import pcbnew as pcb
import sexpdata as sx
from build_design import ROOT,LIB,mm,vec,pos,pad,net,track,via,text,Schematic,tag,prop,child,dump
from route_design import Router

D=ROOT/'mainboard'; P=D/'ed103tc2-main-v1.kicad_pcb'; SCH=D/'ed103tc2-main-v1.kicad_sch'
baseline=ROOT.parent/'ed103tc2_touch_v2/mainboard'
if not baseline.is_dir():baseline=ROOT/'baseline_v2'

def near(a,z):return math.dist(a,z)<.002
def xy(v):return (pcb.ToMM(v.x),pcb.ToMM(v.y))

def main():
    b=pcb.LoadBoard(str(baseline/P.name))
    from fix_u6_outline import correct
    correct(b,D)
    s=sx.loads((baseline/SCH.name).read_text(encoding='utf-8'))
    fs={f.GetReference():f for f in b.GetFootprints()}
    sc=Schematic('ed103tc2-main-v1',SCH,s);child(s,'paper')[1]='A1'
    # These existing labels are separate short pin stubs in the V2 schematic.
    renames={(68.58,128.27):'VIN_RAW',(162.56,29.21):'CH_TXD',
             (162.56,31.75):'CH_RXD',(162.56,46.99):'CH_DTR',(162.56,49.53):'CH_RTS',
             (173.99,116.84):'BAT_DIV_ISOLATED',(281.94,99.06):'RTC_AON'}
    changed=set()
    for item in s:
        if tag(item) not in ['label','global_label']:continue
        a=child(item,'at');k=tuple(round(float(x),2) for x in a[1:3])
        if k in renames:item[1]=renames[k];changed.add(k)
    assert changed==set(renames),(changed,set(renames))
    new=[]
    def add(ref,value,library,footprint,at,pins,sch_at,angle=0):
        symbol=sc.symbol(ref,value,pins,sch_at,'ED103:'+ref,prefix='SW' if ref.startswith('SW') else ref[0])
        f=pcb.FootprintLoad(str(LIB/(library+'.pretty')),footprint)
        f.SetReference(ref);f.SetValue(value);f.SetFPID(pcb.LIB_ID('ED103',ref))
        f.SetPath(pcb.KIID_PATH('/'+sc.root_uuid+'/'+str(child(symbol,'uuid')[1])))
        f.SetPosition(vec(*at));f.SetOrientationDegrees(angle);f.Reference().SetVisible(False);b.Add(f)
        for number,_,nn,_ in pins:
            if nn:pad(f,number).SetNet(net(b,nn if nn in ['GND','VIN','VBUS','BAT+','3.3V'] else '/'+nn))
        new.append(f);return f
    sw=add('SW3','MSK12C02','Button_Switch_SMD','SW_SPDT_Shouhan_MSK12C02',(83,-8.8),
        [('1','OFF','GND','passive'),('2','COM','PWR_EN','passive'),('3','ON','VIN_RAW','passive'),('SH','FRAME','GND','passive')],(650,50),180)
    # The four frame solder tabs share ground; no signal terminal carries load current.
    for p in sw.Pads():
        if p.GetNumber()=='SH':p.SetNet(net(b,'GND'))
    u12=add('U12','TPS22918DBVR','Package_TO_SOT_SMD','SOT-23-6',(62,5),
        [('1','VIN','VIN_RAW','power_in'),('2','GND','GND','power_in'),('3','ON','PWR_EN','input'),
         ('4','CT','PWR_CT','passive'),('5','QOD','PWR_QOD','passive'),('6','VOUT','VIN','power_out')],(650,100))
    u13=add('U13','TMUX1511PWR','Package_SO','TSSOP-14_4.4x5mm_P0.65mm',(50,5),
        [('1','SEL1','UART_3.3V','input'),('2','S1','CH_TXD','passive'),('3','D1','USB_TXD','passive'),
         ('4','SEL2','UART_3.3V','input'),('5','S2','CH_RXD','passive'),('6','D2','USB_RXD','passive'),
         ('7','GND','GND','power_in'),('8','D3','~{DTR}','passive'),('9','S3','CH_DTR','passive'),
         ('10','SEL3','UART_3.3V','input'),('11','D4','~{RTS}','passive'),('12','S4','CH_RTS','passive'),
         ('13','SEL4','UART_3.3V','input'),('14','VDD','3.3V','power_in')],(650,175))
    q2=add('Q2','BSS138','Package_TO_SOT_SMD','SOT-23',(79,7),
        [('1','G','3.3V','input'),('2','S','GPIO_1','passive'),('3','D','BAT_DIV_ISOLATED','passive')],(650,240))
    u14=add('U14','XC6206P332MR-G','Package_TO_SOT_SMD','SOT-23',(74,1),
        [('1','GND','GND','power_in'),('2','VOUT','RTC_AON','power_out'),('3','VIN','VIN_RAW','power_in')],(650,325))
    for ref,value,at,pins,schat in [
        ('C45','1uF/10V',(65,1),[('1','RAW','VIN_RAW','passive'),('2','GND','GND','passive')],(740,65)),
        ('C46','4.7nF/10V',(62,8),[('1','CT','PWR_CT','passive'),('2','GND','GND','passive')],(740,95)),
        ('C47','100nF/10V',(59,1),[('1','VDD','3.3V','passive'),('2','GND','GND','passive')],(740,125)),
        ('R38','1k',(66,8),[('1','OUT','VIN','passive'),('2','QOD','PWR_QOD','passive')],(740,155)),
        ('R39','1M',(73,5),[('1','ON','PWR_EN','passive'),('2','GND','GND','passive')],(740,185)),
        ('R40','100k',(56,8),[('1','USB','UART_3.3V','passive'),('2','GND','GND','passive')],(740,215))]:
        iscap=ref.startswith('C')
        add(ref,value,'Capacitor_SMD' if iscap else 'Resistor_SMD',
            ('C_0805_2012Metric' if ref=='C45' else 'C_0603_1608Metric') if iscap else 'R_0603_1608Metric',at,pins,schat)
    add('C48','1uF/10V','Capacitor_SMD','C_0805_2012Metric',(70,1),[('1','IN','VIN_RAW','passive'),('2','GND','GND','passive')],(740,325))
    add('C49','1uF/10V','Capacitor_SMD','C_0805_2012Metric',(75,8),[('1','OUT','RTC_AON','passive'),('2','GND','GND','passive')],(740,355))
    # Keep existing switched VIN copper. Only the USB/battery merge remains raw.
    pad(fs['Q1'],2).SetNet(net(b,'/VIN_RAW'));pad(fs['D7'],1).SetNet(net(b,'/VIN_RAW'))
    serial={'/USB_TXD','/USB_RXD','/~{DTR}','/~{RTS}'}
    raw_serial={'2':'/CH_TXD','3':'/CH_RXD','13':'/CH_DTR','14':'/CH_RTS'}
    for p in fs['U9'].Pads():
        if p.GetNumber() in raw_serial:p.SetNet(net(b,raw_serial[p.GetNumber()]))
    pad(fs['JP1'],1).SetNet(net(b,'/BAT_DIV_ISOLATED'))
    pad(fs['U7'],8).SetNet(net(b,'/RTC_AON'));pad(fs['C39'],2).SetNet(net(b,'/RTC_AON'))
    remove=[]
    for t in b.GetTracks():
        nn=t.GetNetname()
        if nn in serial:remove.append(t);continue
        if nn=='3.3V':
            if isinstance(t,pcb.PCB_VIA) and near(pos(t),(89.684487,32.4)):remove.append(t);continue
            if not isinstance(t,pcb.PCB_VIA):
                aa,zz=xy(t.GetStart()),xy(t.GetEnd())
                if any(near(aa,k) for k in [(87.055,31.075),(89.125,31.075)]):t.SetNet(net(b,'/RTC_AON'));continue
                if any(near(aa,k) for k in [(89.4,31.35),(89.4,32.115)]):remove.append(t);continue
        if isinstance(t,pcb.PCB_VIA):continue
        a,z=xy(t.GetStart()),xy(t.GetEnd())
        if nn=='VIN':
            if (near(a,(31.0125,43.4)) and near(z,(29.35,43.4))) or (near(a,(29.35,43.4)) and near(z,(28.5,44.25))):
                t.SetNet(net(b,'/VIN_RAW'))
            elif near(a,(31.0125,43.4)) and near(z,(33.7,43.4)):remove.append(t)
        if nn=='/GPIO_1' and (near(a,pos(pad(fs['JP1'],1))) or near(z,pos(pad(fs['JP1'],1)))):remove.append(t)
    for t in remove:b.Remove(t)
    # Round-trip avoids stale SWIG wrappers after topology changes.
    pcb.SaveBoard(str(P),b);b=pcb.LoadBoard(str(P));fs={f.GetReference():f for f in b.GetFootprints()}
    r=Router(b,(24.5,-11,125.5,65),step=.1)
    anchors={}; keep=[]
    for p in fs['U13'].Pads():
        number=int(p.GetNumber());x,y=pos(p)
        vx=(44.7 if number%2 else 45.5) if number<=7 else (54.6 if number%2 else 55.4)
        vy=round(y,1)
        track(b,[(x,y),(vx,vy)],p.GetNetname(),pcb.F_Cu,.2)
        via(b,(vx,vy),p.GetNetname())
        af=pcb.FOOTPRINT(b);af.SetReference('ESCAPE');pp=pcb.PAD(af);pp.SetNumber(str(number));pp.SetSize(vec(.1,.1));pp.SetAttribute(pcb.PAD_ATTRIB_SMD);ll=pcb.LSET();ll.AddLayer(pcb.B_Cu);pp.SetLayerSet(ll);af.Add(pp);pp.SetPosition(vec(vx,vy));pp.SetNet(p.GetNet());keep.append(af);anchors[('U13',str(number))]=pp
    def connect(ra,pa,rb,pb,nn,width=.2):
        aa=anchors.get((ra,str(pa))) or pad(fs[ra],pa);zz=anchors.get((rb,str(pb))) or pad(fs[rb],pb)
        r.width=width;r.connect(aa,zz,nn)
    # Existing VIN stub is a preserved heavy-current branch, anchored by a repair pad.
    # Continue that branch to the load-switch output using the exact exposed endpoint.
    anchor=pcb.FOOTPRINT(b);anchor.SetReference('ANCHOR');ap=pcb.PAD(anchor);ap.SetNumber('1');ap.SetSize(vec(.5,.5));ap.SetAttribute(pcb.PAD_ATTRIB_SMD);ls=pcb.LSET();ls.AddLayer(pcb.F_Cu);ap.SetLayerSet(ls);anchor.Add(ap);ap.SetPosition(vec(33.7,43.4));ap.SetNet(net(b,'VIN'))
    for a,pa,bb,pb,nn in [
        ('U13',2,'U9',2,'/CH_TXD'),('U13',5,'U9',3,'/CH_RXD'),
        ('U13',9,'U9',13,'/CH_DTR'),('U13',12,'U9',14,'/CH_RTS'),
        ('U13',3,'U8',36,'/USB_TXD'),('U13',6,'U8',37,'/USB_RXD'),
        ('U13',8,'Q4',2,'/~{DTR}'),('Q4',2,'R1',2,'/~{DTR}'),
        ('U13',11,'Q3',2,'/~{RTS}'),('Q3',2,'R11',2,'/~{RTS}'),
        ('U13',1,'U13',4,'/UART_3.3V'),('U13',4,'U13',10,'/UART_3.3V'),
        ('U13',10,'U13',13,'/UART_3.3V'),('U13',13,'R40',1,'/UART_3.3V'),
        ('U13',1,'U9',16,'/UART_3.3V'),('Q2',3,'JP1',1,'/BAT_DIV_ISOLATED'),
        ('Q2',2,'U8',39,'/GPIO_1')]:connect(a,pa,bb,pb,nn)
    r.width=.5;r.connect(pad(fs['U12'],6),ap,'VIN')
    connect('U12',1,'Q1',2,'/VIN_RAW',.5)
    connect('U12',1,'C45',1,'/VIN_RAW',.4)
    connect('SW3',3,'U12',1,'/VIN_RAW')
    connect('SW3',2,'U12',3,'/PWR_EN')
    connect('U12',3,'R39',1,'/PWR_EN')
    connect('U12',4,'C46',1,'/PWR_CT')
    connect('U12',5,'R38',2,'/PWR_QOD')
    connect('U12',6,'R38',1,'VIN',.35)
    connect('U14',3,'U12',1,'/VIN_RAW')
    connect('C48',1,'U14',3,'/VIN_RAW')
    connect('U14',2,'C49',1,'/RTC_AON')
    connect('U14',2,'U7',8,'/RTC_AON')
    # New power/ground pins escape to the existing same-net planes or THT anchors.
    for ref,number in [('U12',2),('C45',2),('C46',2),('U13',7),('C47',2),('R39',2),('R40',2),('SW3',1),('U14',1),('C48',2),('C49',2)]:
        connect(ref,number,'J8',2,'GND',.25)
    for ref,number in [('U13',14),('C47',1),('Q2',1)]:connect(ref,number,'J8',1,'3.3V')
    connect('U1',5,'J8',1,'3.3V',.5)
    connect('U1',2,'J8',2,'GND',.3)
    af=pcb.FOOTPRINT(b);af.SetReference('POWER_ANCHOR');pp=pcb.PAD(af);pp.SetNumber('1');pp.SetSize(vec(.1,.1));pp.SetAttribute(pcb.PAD_ATTRIB_SMD);ll=pcb.LSET();ll.AddLayer(pcb.B_Cu);pp.SetLayerSet(ll);af.Add(pp);pp.SetPosition(vec(79.7155,29.4));pp.SetNet(net(b,'3.3V'));keep.append(af)
    r.width=.4;r.connect(pad(fs['U1'],5),pp,'3.3V')
    for p in fs['SW3'].Pads():
        if p.GetNumber()=='SH':
            r.width=.25;r.connect(p,pad(fs['SW3'],1),'GND')
    for f in fs.values():
        if f.GetReference() in {x.GetReference() for x in new}:pcb.FootprintSave(str(D/'ED103.pretty'),f)
    text(b,'POWER',(83,-3.5),.85)
    for g in b.GetDrawings():
        if isinstance(g,pcb.PCB_TEXT):
            g.SetText(g.GetText().replace('V2.0','V3.0'))
            if g.GetText()=='BAT+  BAT-':g.SetPosition(vec(54.6,-.7));g.SetText('+')
            if g.GetText()=='RESET':g.SetPosition(vec(69,-5.7))
            if g.GetText().startswith('ED103TC2 V3.0'):g.SetPosition(vec(65,-8));g.SetText('V3.0')
    text(b,'-',(59.4,-.7),.85)
    fs['SW1'].Reference().SetVisible(False)
    sc.note('V3: SW3 controls TPS22918 after USB/battery merge. OFF retains TP4056 charging.\nTMUX1511 isolates TX/RX/DTR/RTS; Q2 isolates battery ADC.\nUSB alone does not turn the system on while SW3 is OFF.',610,280)
    for label in s:
        if tag(label) in ['label','global_label'] and str(label[1]) in ['RTC_AON','VIN_RAW']:
            label[0]=sx.Symbol('label');label[:]=[a for a in label if tag(a) not in ['shape','property']]
        if tag(label)=='label' and str(label[1])=='VIN':
            label[0]=sx.Symbol('global_label');label.insert(2,[sx.Symbol('shape'),sx.Symbol('input')])
    libfile=D/'ED103.kicad_sym';lib=sx.loads(libfile.read_text(encoding='utf-8'));names={x.GetReference() for x in new}
    lib[:]=[x for x in lib if not(tag(x)=='symbol' and str(x[1]) in names)]
    for definition in sc.libs:
        if tag(definition)=='symbol' and str(definition[1]).startswith('ED103:') and str(definition[1]).split(':')[1] in names:
            definition=copy.deepcopy(definition);definition[1]=str(definition[1]).split(':')[1];lib.append(definition)
    # Router may reuse an existing layer transition; merge exact same-net duplicate vias.
    seen={};duplicates=[]
    for t in b.GetTracks():
        if isinstance(t,pcb.PCB_VIA):
            key=(t.GetNetname(),round(pos(t)[0],4),round(pos(t)[1],4))
            if key in seen:duplicates.append(t)
            else:seen[key]=t
    for t in duplicates:b.Remove(t)
    # Merge close same-net layer transitions, reconnecting their trace endpoints.
    vias=[t for t in b.GetTracks() if isinstance(t,pcb.PCB_VIA)]
    removed=set()
    for i,a in enumerate(vias):
        if i in removed:continue
        for j in range(i+1,len(vias)):
            if j in removed:continue
            z=vias[j]
            if a.GetNetCode()!=z.GetNetCode() or math.dist(pos(a),pos(z))>=.55:continue
            oldxy=pos(z)
            for t in b.GetTracks():
                if isinstance(t,pcb.PCB_VIA) or t.GetNetCode()!=a.GetNetCode():continue
                if near(xy(t.GetStart()),oldxy):t.SetStart(a.GetPosition())
                if near(xy(t.GetEnd()),oldxy):t.SetEnd(a.GetPosition())
            b.Remove(z);removed.add(j)
    dump(lib,libfile);dump(s,SCH);pcb.ZONE_FILLER(b).Fill(b.Zones());pcb.SaveBoard(str(P),b)
    print('V3 written; not released until ERC/DRC/parity and power topology audit pass.')

if __name__=='__main__':main()
