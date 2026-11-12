"""Incremental v2 edits, preserving routed v1 as the reference baseline."""
import shutil
import pcbnew as pcb
import sexpdata as sx
from build_design import ROOT,LIB,mm,vec,pos,pad,net,track,via,text,Schematic,tag,prop,child,dump
from route_design import Router

D=ROOT/'mainboard'
P=D/'ed103tc2-main-v1.kicad_pcb'
SCH=D/'ed103tc2-main-v1.kicad_sch'

def main():
    baseline=ROOT.parent/'ed103tc2_touch_v1/mainboard'
    if not baseline.is_dir():baseline=ROOT/'baseline_v1'
    b=pcb.LoadBoard(str(baseline/P.name))
    fs={x.GetReference():x for x in b.GetFootprints()}
    s=sx.loads((baseline/SCH.name).read_text(encoding='utf-8'))
    old=b.FindFootprintByReference('J5')
    oldpath=old.GetPath()
    old.SetReference('J10');old.SetValue('BAT_WIRE_DNP');old.SetFPID(pcb.LIB_ID('ED103','J10'))
    old.SetAttributes(old.GetAttributes()|pcb.FP_DNP)
    sc=Schematic('ed103tc2-main-v1',SCH,s)
    child(s,'paper')[1]='A2'
    sym=sc.symbol('J10','BAT_WIRE_DNP',[('1','BAT-','GND','passive'),('2','BAT+','BAT+','passive')],(470,330),'ED103:J10',prefix='J',dnp=True)
    old.SetPath(pcb.KIID_PATH('/'+sc.root_uuid+'/'+str(child(sym,'uuid')[1])))
    pcb.FootprintSave(str(D/'ED103.pretty'),old)
    f=pcb.FootprintLoad(str(LIB/'Connector_JST.pretty'),'JST_PH_S2B-PH-SM4-TB_1x02-1MP_P2.00mm_Horizontal')
    f.SetReference('J5');f.SetValue('S2B-PH-SM4-TB');f.SetPath(oldpath)
    f.SetFPID(pcb.LIB_ID('ED103','J5'));f.SetPosition(vec(57,-5));f.SetOrientationDegrees(180)
    f.Reference().SetVisible(False);b.Add(f)
    pad(f,1).SetNet(net(b,'GND'));pad(f,2).SetNet(net(b,'BAT+'))
    pcb.FootprintSave(str(D/'ED103.pretty'),f)
    for sym in s:
        if tag(sym)=='symbol' and prop(sym,'Reference')=='J5':
            prop(sym,'Value','S2B-PH-SM4-TB')
    r=Router(b,(24.5,-11,125.5,65),step=.1)
    r.width=.5
    assert pad(fs['C16'],2).GetNetname()=='BAT+'
    r.connect(pad(f,2),pad(fs['C16'],2),'BAT+')
    r.width=.3
    r.connect(pad(f,1),pad(fs['J8'],2),'GND')
    text(b,'BAT+  BAT-', (57,1.3),.85)
    text(b,'1',(111.8,48.95),.85)
    # Triangle points toward the physical U6 pad 1, never onto its mask opening.
    for a,z in [((112.15,48.7),(112.65,48.95)),((112.65,48.95),(112.15,49.2)),((112.15,49.2),(112.15,48.7))]:
        g=pcb.PCB_SHAPE(b);g.SetShape(pcb.SHAPE_T_SEGMENT);g.SetStart(vec(*a));g.SetEnd(vec(*z));g.SetLayer(pcb.F_SilkS);g.SetWidth(mm(.12));b.Add(g)
    for g in b.GetDrawings():
        if isinstance(g,pcb.PCB_TEXT) and g.GetText().startswith('TOUCH:'):
            g.SetText('J8 TOUCH');g.SetPosition(vec(42,-8))
    # Match actual connector drawing, preserving all 40 signal-pad centres.
    u=fs['U6']
    u.SetValue('FPC-05FB-40PH20')
    u.SetKeywords('connector XUNPU FPC-05FB-40PH20 dual-contact horizontal')
    u.GetFieldByName('LCSC').SetText('C2856837')
    u.SetLibDescription('XUNPU FPC-05FB-NPH20 drawing Rev A: 40p 0.5mm dual contact, 2mm high, 0.30mm FPC')
    for p in u.Pads():
        if p.GetNumber()=='MP':
            # Old pad centres +/-11.65, new centres +/-11.30 along pin row.
            local=p.GetFPRelativePosition()
            p.SetFPRelativePosition(vec(11.3 if pcb.ToMM(local.x)>0 else -11.3, 1.4))
            p.SetSize(vec(2,1.8))
        else:p.SetSize(vec(.3,1.2))
    for g in list(u.GraphicalItems()):u.Remove(g)
    for layer,rect in [(pcb.F_Fab,(-11.75,-1.65,11.75,3.25)),(pcb.F_CrtYd,(-12.55,-2.7,12.55,3.6))]:
        x0,y0,x1,y1=rect
        for a,z in [((x0,y0),(x1,y0)),((x1,y0),(x1,y1)),((x1,y1),(x0,y1)),((x0,y1),(x0,y0))]:
            g=pcb.PCB_SHAPE(u);g.SetShape(pcb.SHAPE_T_SEGMENT);g.SetStart(vec(*a));g.SetEnd(vec(*z));g.SetLayer(layer);g.SetWidth(mm(.05 if layer==pcb.F_CrtYd else .1));u.Add(g)
    u.Models().clear()
    pcb.FootprintSave(str(D/'ED103.pretty'),u)
    # Clear the larger dual-contact connector's mounting pad.
    moves={(117.9,29.1):(117.9,29.8),(116.9,29.1):(116.2,29.8)}
    for t in b.GetTracks():
        if t.GetNetname()!='/15V':continue
        if isinstance(t,pcb.PCB_VIA):
            key=tuple(round(x,3) for x in pos(t))
            if key in moves:t.SetPosition(vec(*moves[key]))
        else:
            for getter,setter in [(t.GetStart,t.SetStart),(t.GetEnd,t.SetEnd)]:
                v=getter();key=(round(pcb.ToMM(v.x),3),round(pcb.ToMM(v.y),3))
                if key in moves:setter(vec(*moves[key]))
    for sym in s:
        if tag(sym)=='symbol' and prop(sym,'Reference')=='U6':prop(sym,'Value','FPC-05FB-40PH20')
        if tag(sym)=='label' and str(sym[1])=='-20V' and child(sym,'at')[1:3]==[373.38,29.21]:sym[1]='VGL_PANEL'
    # Back-side removable zero-ohm link isolates panel VGL, leaving PMIC feedback upstream.
    sym=sc.symbol('R37','0R',[('1','PMIC','-20V','passive'),('2','PANEL','VGL_PANEL','passive')],(470,355),'ED103:R37',prefix='R')
    rr=pcb.FootprintLoad(str(LIB/'Resistor_SMD.pretty'),'R_0402_1005Metric')
    rr.SetReference('R37');rr.SetValue('0R');rr.SetFPID(pcb.LIB_ID('ED103','R37'))
    rr.SetPath(pcb.KIID_PATH('/'+sc.root_uuid+'/'+str(child(sym,'uuid')[1])))
    rr.SetPosition(vec(115.575,48.95));b.Add(rr);rr.Flip(rr.GetPosition(),False);rr.SetOrientationDegrees(180)
    pad(rr,1).SetNet(net(b,'/-20V'));pad(rr,2).SetNet(net(b,'/VGL_PANEL'))
    pad(u,1).SetNet(net(b,'/VGL_PANEL'))
    for t in b.GetTracks():
        if isinstance(t,pcb.PCB_VIA) or t.GetNetname()!='/-20V':continue
        a=(round(pcb.ToMM(t.GetStart().x),3),round(pcb.ToMM(t.GetStart().y),3))
        z=(round(pcb.ToMM(t.GetEnd().x),3),round(pcb.ToMM(t.GetEnd().y),3))
        if a==(113.6,48.95) and z==(116.15,48.95):
            t.SetEnd(vec(114.9,48.95));t.SetNet(net(b,'/VGL_PANEL'))
        elif a==(116.15,48.95) and z==(116.2,48.9):t.SetLayer(pcb.B_Cu)
    via(b,(114.9,48.95),'/VGL_PANEL')
    rr.Reference().SetVisible(False)
    pcb.FootprintSave(str(D/'ED103.pretty'),rr)
    pcb.FootprintSave(str(D/'ED103.pretty'),u)
    obsolete=[t for t in b.GetTracks() if isinstance(t,pcb.PCB_VIA) and t.GetNetname()=='/-20V' and all(abs(a-z)<.001 for a,z in zip(pos(t),(116.2,48.9)))]
    for t in obsolete:b.Remove(t)
    flag=sc.symbol('#FLG1001','VGL_POWER_FLAG',[('1','PWR','VGL_PANEL','power_out')],(470,380),'',prefix='#FLG')
    child(flag,'in_bom')[1]=sx.Symbol('no');child(flag,'on_board')[1]=sx.Symbol('no')
    for label in s:
        if tag(label)=='label' and str(label[1])=='BAT+':
            label[0]=sx.Symbol('global_label');label.insert(2,[sx.Symbol('shape'),sx.Symbol('input')])
    libfile=D/'ED103.kicad_sym'
    lib=sx.loads(libfile.read_text(encoding='utf-8'))
    names={'J10','R37','#FLG1001'}
    lib[:]=[x for x in lib if not(tag(x)=='symbol' and str(x[1]) in names)]
    for definition in sc.libs:
        if tag(definition)=='symbol' and str(definition[1]) in ['ED103:J10','ED103:R37','ED103:#FLG1001']:
            import copy
            definition=copy.deepcopy(definition);definition[1]=str(definition[1]).split(':',1)[1];lib.append(definition)
    dump(lib,libfile)
    for sym in s:
        if tag(sym)=='symbol' and prop(sym,'Reference')=='U5':prop(sym,'Value','XC6206P332MR-G')
    fs['U5'].SetValue('XC6206P332MR-G')
    for g in b.GetDrawings():
        if isinstance(g,pcb.PCB_TEXT):g.SetText(g.GetText().replace('ED103TC2 V1.0','ED103TC2 V2.0'))
    pcb.ZONE_FILLER(b).Fill(b.Zones())
    pcb.SaveBoard(str(P),b)
    dump(s,SCH)
    print('Updated battery and screen connector; inspect U6 local axes before release')

if __name__=='__main__':main()
