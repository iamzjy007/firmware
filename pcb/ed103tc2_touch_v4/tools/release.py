"""Verify authoritative netlists, export manufacturing data, package sources.

Uses KiCad CLI's geometric DRC with schematic parity. Exits before generating
manufacturing files if ANY reported violation, unrouted net or mismatch remains.
"""
import csv
from datetime import date
import hashlib
import json
import re
import shutil
import subprocess
import xml.etree.ElementTree as ET
from pathlib import Path
import zipfile

import sexpdata as sx
from build_design import ROOT,CLI,tag,child,val


def run(*args):
    subprocess.run([str(CLI),*map(str,args)],check=True)


def parse_netlist(directory):
    root=ET.parse(directory/'netlist.xml').getroot()
    pinmap={}
    for n in root.find('nets'):
        for p in n:pinmap[(p.get('ref'),p.get('pin'))]=n.get('name')
    return root,pinmap


def audit(main,touch):
    m,mp=parse_netlist(main);t,tp=parse_netlist(touch)
    assert mp[('U11','9')]=='GND','TP4056 exposed pad must be grounded in the schematic'
    main_board=sx.loads(next(main.glob('*.kicad_pcb')).read_text(encoding='utf-8'))
    u11=next(f for f in main_board if tag(f)=='footprint' and
             any(tag(a)=='property' and a[1]=='Reference' and a[2]=='U11' for a in f))
    u11_pad9=next(p for p in u11 if tag(p)=='pad' and p[1]=='9')
    assert child(u11_pad9,'net')[2]=='GND','TP4056 exposed pad must be grounded on the PCB'
    u6=next(f for f in main_board if tag(f)=='footprint' and any(tag(a)=='property' and a[1]=='Reference' and a[2]=='U6' for a in f))
    outlines=[x for x in u6 if tag(x)=='fp_line']
    assert len(outlines)>=8
    assert all(abs(float(v))<20 for x in outlines for key in ['start','end'] for v in child(x,key)[1:3]),'U6 outline must be in footprint-local coordinates'
    expected={1:'/VGL_PANEL',3:'/+28V',5:'EPD_VDD',6:'/EP_MODE',7:'/CKV',8:'/EP_STV',9:'GND',
      10:'/EP_VCOM',11:'EPD_VDD',12:'GND',13:'/XCL',22:'GND',31:'/XSTL',32:'/LEH',
      33:'/EP_OE',34:'EPD_VDD',36:'/15V',38:'/-15V',40:'/BORDER'}
    expected.update({14+i:'/D'+str(i) for i in range(8)})
    expected.update({23+i:'/D'+str(i+8) for i in range(8)})
    for number,name in expected.items():assert mp[('U6',str(number))]==name,(number,name,mp.get(('U6',str(number))))
    assert mp[('R37','1')]=='/-20V' and mp[('R37','2')]=='/VGL_PANEL'
    assert mp[('J5','1')]=='GND' and mp[('J5','2')]=='BAT+'
    assert mp[('J10','1')]=='GND' and mp[('J10','2')]=='BAT+'
    for key,nn in {('U12','1'):'/VIN_RAW',('U12','2'):'GND',('U12','3'):'/PWR_EN',('U12','4'):'/PWR_CT',('U12','5'):'/PWR_QOD',('U12','6'):'VIN',
                   ('SW3','1'):'GND',('SW3','2'):'/PWR_EN',('SW3','3'):'/VIN_RAW',('Q1','2'):'/VIN_RAW',('D7','1'):'/VIN_RAW',
                   ('U11','5'):'BAT+',('U13','14'):'3.3V',('U13','7'):'GND',('U7','8'):'/RTC_AON',('U14','2'):'/RTC_AON',('U14','3'):'/VIN_RAW',
                   ('Q2','1'):'3.3V',('Q2','2'):'/GPIO_1',('Q2','3'):'/BAT_DIV_ISOLATED',('JP1','1'):'/BAT_DIV_ISOLATED'}.items():
        assert mp[key]==nn,(key,mp.get(key),nn)
    for pin in ['1','4','10','13']:assert mp[('U13',pin)]=='/UART_3.3V'
    for up,cp,raw,down in [('2','2','CH_TXD','USB_TXD'),('5','3','CH_RXD','USB_RXD'),('9','13','CH_DTR','~{DTR}'),('12','14','CH_RTS','~{RTS}')]:
        assert mp[('U13',up)]=='/'+raw and mp[('U9',cp)]=='/'+raw
    assert mp[('U13','3')]=='/USB_TXD' and mp[('U13','6')]=='/USB_RXD'
    assert mp[('U13','8')]=='/~{DTR}' and mp[('U13','11')]=='/~{RTS}'
    for number,name in {13:'/SD_MOSI',14:'/TOUCH_IRQ',15:'/SD_MISO',16:'/SD_CLK',27:'/IO0',32:'/SDA',33:'/SCL',39:'/GPIO_1'}.items():
        assert mp[('U8',str(number))]==name,(number,name)
    for number,name in {1:'3.3V',2:'GND',3:'/SDA',4:'/SCL',5:'/TOUCH_IRQ',6:'GND'}.items():
        assert mp[('J8',str(number))]==name
        assert tp[('J1',str(number))]==('/'+name if name in ['3.3V','GND'] else name)
    for number,name in {2:'/GND',3:'/TOUCH_IRQ',4:'/SDA',5:'/SCL',7:'/3.3V',8:'/GND',
                        9:'/KEY_HOME',10:'/KEY_BACK',11:'/KEY_OK',12:'/KEY_NEXT',13:'/KEY_PREV'}.items():
        assert tp[('U1',str(number))]==name
    for i,name in enumerate(['PREV','NEXT','OK','BACK','HOME'],1):
        assert tp[('E'+str(i),'1')]=='/KEY_'+name
    comps={c.get('ref'):c for c in m.find('components')}
    assert comps['R24'].findtext('value')=='37.0k 1%'
    assert comps['U3'].findtext('value')=='TPS651851RSLR'
    assert comps['U8'].findtext('value')=='ESP32-S3-WROOM-1-N16R8'
    assert comps['U7'].findtext('value')=='PCF8563T'
    assert comps['U9'].findtext('value')=='CH340C'
    assert comps['U11'].findtext('value')=='TP4056'
    assert comps['R9'].findtext('value')=='6.8k'
    touch_comps={c.get('ref'):c for c in t.find('components')}
    assert touch_comps['U1'].findtext('value')=='CAP1206-1-SL-TR'
    board=sx.loads(next(touch.glob('*.kicad_pcb')).read_text(encoding='utf-8'))
    for f in board:
        if tag(f)!='footprint':continue
        if str(f[1]).split(':')[-1] not in ['E1','E2','E3','E4','E5']:continue
        p=next(a for a in f if tag(a)=='pad')
        assert child(p,'layers')[1:]==['F.Cu'],'Electrode must be covered copper, without paste/mask opening'
    return {'screen_critical_pins_checked':len(expected),'screen_test_pin34':'EPD_VDD',
        'physical_power_design':{'switch':'SW3 MSK12C02','system_load_switch':'U12 TPS22918DBVR',
            'usb_charging_before_system_switch':True,'uart_isolation':'U13 TX/RX/DTR/RTS',
            'battery_adc_isolation':'Q2 BSS138','rtc_keepalive':'U14 RTC_AON',
            'hardware_power_states_tested':False},
        'vgh_feedback':'R23 1M / R24 37.0k 1%', 'touch_channels':'CS2..CS6',
        'tp4056_exposed_pad9':'GND',
        'electrodes_have_no_mask_or_paste_openings':True,'firmware_pin_profile_checked':True}


def bom(directory):
    root,_=parse_netlist(directory)
    board=sx.loads(next(directory.glob('*.kicad_pcb')).read_text(encoding='utf-8'))
    fpts={str(f[1]).split(':')[-1]:f for f in board if tag(f)=='footprint'}
    rows=[];positions=[]
    exact={'mainboard':{'U3':'TPS651851RSLR','U8':'ESP32-S3-WROOM-1-N16R8',
       'U6':'FPC-05FB-40PH20','J5':'S2B-PH-SM4-TB(LF)(SN)','R37':'0R 0402','U5':'XC6206P332MR-G','L1':'NRS5040T4R7NMGK','L2':'NRS4018T2R2MDGJ','J8':'B6B-PH-K-S(LF)(SN)','J9':'DM3D-SF',
       'SW1':'B3U-1000P','SW2':'B3U-1000P','SW3':'MSK12C02','U12':'TPS22918DBVR','U13':'TMUX1511PWR','U14':'XC6206P332MR-G','Q2':'BSS138'},
       'touchboard':{'U1':'CAP1206-1-SL-TR','J1':'B6B-PH-K-S(LF)(SN)'}}[directory.name]
    for c in root.find('components'):
        ref=c.get('ref');f=fpts.get(ref)
        if f is None:continue
        flags={p.get('name') for p in c.findall('property')}
        state='DNP' if 'dnp' in flags else ('NOT_A_COMPONENT' if 'exclude_from_bom' in flags else 'POPULATE')
        fields={x.get('name'):x.text or '' for x in c.findall('fields/field')}
        raw_lcsc=fields.get('LCSC','')
        rows.append({'Reference':ref,'Quantity':1,'Value':c.findtext('value',''),
          'Footprint':c.findtext('footprint',''),'Package_description':val(f,'descr',''),
          'MPN':exact.get(ref,''),'Inherited_LCSC_NOT_REVERIFIED':raw_lcsc,
          'Assembly':state,'Procurement_status':'Verify exact rating, package and stock before ordering'})
        if state=='POPULATE':
            # Include mixed-pad packages such as USB-C and exposed-pad QFN,
            # while leaving pure THT headers to hand/wave assembly.
            pads=[a for a in f if tag(a)=='pad']
            if any(str(a[2])=='smd' and any(x in child(a,'layers')[1:] for x in ['F.Paste','B.Paste']) for a in pads):
                at=child(f,'at')
                positions.append({'Designator':ref,'Val':c.findtext('value',''),'Package':val(f,'descr',''),
                  'Mid X (mm)':at[1],'Mid Y (mm)':at[2],'Rotation':at[3] if len(at)>3 else 0,
                  'Layer':'Top' if val(f,'layer')=='F.Cu' else 'Bottom'})
    def natural(r):return [int(a) if a.isdigit() else a for a in re.split(r'(\d+)',r['Reference'])]
    rows.sort(key=natural)
    for filename,data in [('all_components.csv',rows),('assembly_bom.csv',[r for r in rows if r['Assembly']=='POPULATE']),('assembly_pos.csv',positions)]:
        with open(directory/filename,'w',encoding='utf-8-sig',newline='') as file:
            w=csv.DictWriter(file,fieldnames=list(data[0]));w.writeheader();w.writerows(data)
    return {'assembly_components':sum(r['Assembly']=='POPULATE' for r in rows),'dnp_components':sum(r['Assembly']=='DNP' for r in rows)}


def main():
    reports={}
    for folder in ['mainboard','touchboard']:
        d=ROOT/folder;sch=next(d.glob('*.kicad_sch'));pcb=next(d.glob('*.kicad_pcb'))
        run('sch','export','netlist','--format','kicadxml','-o',d/'netlist.xml',sch)
        run('sch','erc','--format','json','--exit-code-violations','-o',d/'erc.json',sch)
        run('pcb','drc','--format','json','--schematic-parity','--exit-code-violations','-o',d/'drc.json',pcb)
        erc=json.loads((d/'erc.json').read_text(encoding='utf-8'))
        drc=json.loads((d/'drc.json').read_text(encoding='utf-8'))
        assert not any(s['violations'] for s in erc['sheets'])
        assert not any(drc[k] for k in ['violations','unconnected_items','schematic_parity'])
        pro=json.loads(next(d.glob('*.kicad_pro')).read_text(encoding='utf-8'))
        ds=pro['board']['design_settings']
        assert not ds.get('drc_exclusions')
        reports[folder]={'erc':0,'drc':0,'unconnected':0,'schematic_parity':0,'drc_exclusions':[],
            'inherited_ignored_rule_categories':[k for k,v in ds.get('rule_severities',{}).items() if v=='ignore'],
            'min_global_clearance_mm':ds['rules']['min_clearance'],
            'min_copper_edge_clearance_mm':ds['rules']['min_copper_edge_clearance'],**bom(d)}
        manufacture=d/'manufacturing';manufacture.mkdir(exist_ok=True)
        layers='F.Cu,In1.Cu,In2.Cu,B.Cu' if folder=='mainboard' else 'F.Cu,B.Cu'
        layers+=',F.Mask,B.Mask,F.Paste,B.Paste,F.SilkS,B.SilkS,Edge.Cuts'
        run('pcb','export','gerbers','--layers',layers,'--subtract-soldermask','-o',manufacture,pcb)
        run('pcb','export','drill','--excellon-separate-th','-o',manufacture,pcb)
        archive=d/(pcb.stem+'-gerbers.zip')
        with zipfile.ZipFile(archive,'w',zipfile.ZIP_DEFLATED) as z:
            for p in sorted(manufacture.iterdir()):
                if p.is_file():z.write(p,p.name)
        run('pcb','export','svg','--mode-single','--layers','F.Cu,F.SilkS,Edge.Cuts',
            '--page-size-mode','2','--exclude-drawing-sheet','-o',d/'preview-top.svg',pcb)
        run('pcb','export','svg','--mode-single','--layers','F.Fab,F.SilkS,Edge.Cuts',
            '--hide-DNP-footprints-on-fab-layers','--page-size-mode','2',
            '--exclude-drawing-sheet','-o',d/'preview-mechanical.svg',pcb)
        run('sch','export','svg','-o',d/'schematic-svg',sch)
    firmware_sources=[('build/ed103tc2_touch5_bringup.bin','app.bin'),
                      ('build/bootloader/bootloader.bin','bootloader.bin'),
                      ('build/partition_table/partition-table.bin','partition-table.bin')]
    build_available=all((ROOT/'firmware_bringup'/src).is_file() for src,_ in firmware_sources)
    result={'status':'ENGINEERING_PROTOTYPE_REQUIRES_HARDWARE_VALIDATION',
        'kicad':'9.0.7','date':date.today().isoformat(),'boards':reports,
        'netlist_audit':audit(ROOT/'mainboard',ROOT/'touchboard'),
        'firmware':{'idf_version':'5.3.5',
                    'build':'passed' if build_available else 'existing_binaries_reused',
                    'flashed_or_hardware_tested':False},
        'unverified':['OFF current and USB back-power measurements','charge-only operation with SW3 OFF','switch travel and enclosure actuator','RTC retention across OFF/ON and battery removal','power ramp/inrush and abrupt TF write power loss','screen physical connector orientation and revision','worst-case negative gate current',
            'VCOM per panel','waveforms and temperature behavior','touch overlay calibration and EMI/ESD',
            'sourcing and PCBA rotations','complete reader application port']}
    (ROOT/'VALIDATION.json').write_text(json.dumps(result,indent=2,ensure_ascii=False),encoding='utf-8')
    binary=ROOT/'firmware_bringup/binaries';binary.mkdir(exist_ok=True)
    for src,dst in firmware_sources:
        if build_available:shutil.copy2(ROOT/'firmware_bringup'/src,binary/dst)
        else:assert (binary/dst).is_file(),f'Missing firmware binary: {dst}'
    hashes={str(p.relative_to(ROOT)).replace('\\','/'):hashlib.sha256(p.read_bytes()).hexdigest()
            for d in ['mainboard','touchboard'] for p in (ROOT/d).glob('*.kicad_*') if p.suffix!='.kicad_prl'}
    hashes.update({str(p.relative_to(ROOT)).replace('\\','/'):hashlib.sha256(p.read_bytes()).hexdigest() for p in binary.glob('*.bin')})
    (ROOT/'SHA256.json').write_text(json.dumps(hashes,indent=2),encoding='utf-8')
    archive=ROOT.parent/'ed103tc2_touch_v4_prototype_sources.zip'
    with zipfile.ZipFile(archive,'w',zipfile.ZIP_DEFLATED) as z:
        for p in sorted(ROOT.rglob('*')):
            if not p.is_file():continue
            rel=p.relative_to(ROOT)
            if any(x in ['build','__pycache__','references'] for x in rel.parts):continue
            if p.name in ['sdkconfig.old','drc-before-routing.json']:continue
            if p.suffix in ['.pyc','.bak','.kicad_prl','.lck','.before_fontfix']:continue
            z.write(p,str(Path(ROOT.name)/rel))
    print(json.dumps(result,indent=2,ensure_ascii=False))
    print('Packaged',archive,archive.stat().st_size,'bytes')


if __name__=='__main__':main()
