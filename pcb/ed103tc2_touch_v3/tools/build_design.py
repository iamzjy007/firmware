"""Reproducible ED103TC2 controller + CAP1206 five-key board.

Run with KiCad 9's Python (pcbnew) and sexpdata installed. No source files
outside this output directory are modified. Upstream revision is recorded.
"""
from __future__ import annotations
import copy
import json
import math
import os
from pathlib import Path
import shutil
import subprocess
import uuid
import xml.etree.ElementTree as ET

import pcbnew as pcb
import sexpdata as sx

ROOT = Path(__file__).resolve().parents[1]
WORK = ROOT.parents[1]
UPSTREAM = WORK / "pcb/upstream_epdiy_hardware"
SOURCE = UPSTREAM / "epdiy-v7"
KICAD = Path(pcb.__file__).resolve().parents[3]
# Standard Windows distribution keeps pcbnew in bin/Lib/site-packages.
while not (KICAD / "bin/kicad-cli.exe").exists():
    KICAD = KICAD.parent
fontconfig = KICAD / "etc/fonts/fonts.conf"
if fontconfig.exists() and not Path(os.environ.get("FONTCONFIG_FILE", "")).is_file():
    os.environ["FONTCONFIG_FILE"] = str(fontconfig)
CLI = KICAD / "bin/kicad-cli.exe"
LIB = KICAD / "share/kicad/footprints"
S = sx.Symbol
IO = pcb.PCB_IO_KICAD_SEXPR()


def uid():
    return str(uuid.uuid4())


def tag(x):
    return str(x[0]) if isinstance(x, list) and x else ""


def child(x, key):
    return next((a for a in x if tag(a) == key), None)


def val(x, key, default=None):
    c = child(x, key)
    return c[1] if c else default


def prop(x, key, value=None):
    c = next((a for a in x if tag(a) == "property" and a[1] == key), None)
    if value is not None:
        if c:
            c[2] = value
        else:
            x.append([S("property"), key, value, [S("at"), 0, 0, 0],
                      [S("effects"), [S("font"), [S("size"), 1.27, 1.27]], S("hide")]])
    return c[2] if c else None


def dump(d, path):
    # Top-level records on separate lines; KiCad can reformat through its editor.
    text = "(" + str(d[0]) + "\n" + "\n".join("  " + sx.dumps(x) for x in d[1:]) + "\n)\n"
    Path(path).write_text(text, encoding="utf-8")


def replace_strings(x, mapping):
    if isinstance(x, list):
        return [replace_strings(a, mapping) for a in x]
    return mapping.get(x, x) if isinstance(x, str) else x


def mm(v):
    return pcb.FromMM(v)


def vec(x, y):
    return pcb.VECTOR2I(mm(x), mm(y))


def pos(p):
    v = p.GetPosition()
    return (pcb.ToMM(v.x), pcb.ToMM(v.y))


def text(b, content, xy, size=1, layer=pcb.F_SilkS):
    t = pcb.PCB_TEXT(b)
    t.SetText(content)
    t.SetPosition(vec(*xy))
    t.SetTextSize(vec(size, size))
    t.SetTextThickness(mm(0.15))
    t.SetLayer(layer)
    b.Add(t)
    return t


def net(b, name):
    n = b.FindNet(name)
    if n and n.GetNetCode() >= 0:
        return n
    n = pcb.NETINFO_ITEM(b, name)
    b.Add(n)
    return n


def fp(b, library, name, ref, value, xy, angle=0):
    f = pcb.FootprintLoad(str(LIB / (library + ".pretty")), name)
    if not f:
        raise RuntimeError(f"Missing {library}:{name}")
    f.SetReference(ref)
    f.SetValue(value)
    f.SetFPID(pcb.LIB_ID(library, name))
    f.SetPosition(vec(*xy))
    f.SetOrientationDegrees(angle)
    b.Add(f)
    return f


def pad(f, number):
    return next(p for p in f.Pads() if p.GetNumber() == str(number))


def assign(b, f, mapping):
    for p in f.Pads():
        name = mapping.get(p.GetNumber())
        if name:
            p.SetNet(net(b, name))


def track(b, points, name, layer=pcb.F_Cu, width=0.25):
    for a, z in zip(points, points[1:]):
        if math.dist(a, z) < 0.0001:
            continue
        t = pcb.PCB_TRACK(b)
        t.SetStart(vec(*a))
        t.SetEnd(vec(*z))
        t.SetWidth(mm(width))
        t.SetLayer(layer)
        t.SetNet(net(b, name))
        b.Add(t)


def via(b, xy, name):
    v = pcb.PCB_VIA(b)
    v.SetPosition(vec(*xy))
    v.SetWidth(mm(0.6))
    v.SetDrill(mm(0.3))
    v.SetViaType(pcb.VIATYPE_THROUGH)
    v.SetLayerPair(pcb.F_Cu, pcb.B_Cu)
    v.SetNet(net(b, name))
    b.Add(v)
    return v


def rect_edge(b, x0, y0, x1, y1):
    for a, z in [((x0,y0),(x1,y0)),((x1,y0),(x1,y1)),
                 ((x1,y1),(x0,y1)),((x0,y1),(x0,y0))]:
        g = pcb.PCB_SHAPE(b)
        g.SetShape(pcb.SHAPE_T_SEGMENT)
        g.SetStart(vec(*a)); g.SetEnd(vec(*z))
        g.SetLayer(pcb.Edge_Cuts); g.SetWidth(mm(0.05)); b.Add(g)


class Schematic:
    def __init__(self, name, path, tree=None, paper="A4"):
        self.name, self.path = name, path
        self.d = tree if tree is not None else sx.loads(
            f'(kicad_sch (version 20230121) (generator eeschema) (uuid {uid()}) '
            f'(paper "{paper}") (lib_symbols))')
        self.libs = child(self.d, "lib_symbols")
        self.root_uuid = str(val(self.d, "uuid"))

    def label(self, name, x, y, angle=0):
        self.d.append(sx.loads(
            f'(label "{name}" (at {x} {y} {angle}) '
            f'(effects (font (size 1.0 1.0)) (justify left bottom)) (uuid {uid()}))'))
        if name=='3.3V' and self.name=='ed103tc2-main-v1':
            self.d[-1][0]=S('global_label');self.d[-1].insert(2,[S('shape'),S('input')])

    def note(self, text_, x, y, size=1.27):
        self.d.append([S("text"), text_, [S("at"), x, y, 0],
                       [S("effects"), [S("font"), [S("size"), size, size]],
                        [S("justify"), S("left")]], [S("uuid"), S(uid())]])

    def symbol(self, ref, value, pins, xy, footprint="", prefix="U", dnp=False):
        """Rectangular, fully numbered symbols with named labelled pin stubs.

        pins: (number, pin name, net name or None, electrical type), split
        evenly down left/right. NC markers are added for unused pins.
        """
        xy=tuple(round(round(v/1.27)*1.27,6) for v in xy)
        libid = "ED103:" + ref
        leftn = math.ceil(len(pins)/2)
        height = max(leftn, len(pins)-leftn) * 2.54 + 2.54
        body = [[S("symbol"), ref + "_0_1",
                 sx.loads(f'(rectangle (start -7.62 {height/2}) (end 7.62 {-height/2}) '
                          '(stroke (width 0.254) (type default)) (fill (type background)))')]]
        pinbody = [S("symbol"), ref + "_1_1"]
        coords = []
        for i, (number, pname, nname, ptype) in enumerate(pins):
            left = i < leftn
            row = i if left else i-leftn
            px = -10.16 if left else 10.16
            py = (height/2 - 2.54) - row*2.54
            ang = 0 if left else 180
            pinbody.append(sx.loads(
                f'(pin {ptype} line (at {px} {py} {ang}) (length 2.54) '
                f'(name "{pname}" (effects (font (size 0.9 0.9)))) '
                f'(number "{number}" (effects (font (size 0.9 0.9)))))'))
            coords.append((round(xy[0]+px,6), round(xy[1]-py,6), nname, left))
        definition = [S("symbol"), libid, [S("pin_names"), [S("offset"), 0.5]],
                      [S("in_bom"), S("yes")], [S("on_board"), S("yes")],
                      [S("property"), "Reference", prefix, [S("at"), 0, height/2+2.54, 0],
                       [S("effects"), [S("font"), [S("size"), 1.27, 1.27]]]],
                      [S("property"), "Value", value, [S("at"), 0, -height/2-2.54, 0],
                       [S("effects"), [S("font"), [S("size"), 1.27, 1.27]]]],
                      *body, pinbody]
        self.libs.append(definition)
        instance = [S("symbol"), [S("lib_id"), libid], [S("at"), *xy, 0],
                    [S("unit"), 1], [S("in_bom"), S("yes")], [S("on_board"), S("yes")],
                    [S("dnp"), S("yes" if dnp else "no")], [S("uuid"), S(uid())]]
        for key, value_, yy in [("Reference",ref,xy[1]-height/2-2.54),
                                 ("Value",value,xy[1]+height/2+2.54),
                                 ("Footprint",footprint,xy[1])]:
            effects = [S("effects"), [S("font"), [S("size"), 1.0, 1.0]]]
            if key == "Footprint": effects.append(S("hide"))
            instance.append([S("property"), key, value_, [S("at"), xy[0], yy, 0], effects])
        for number, *_ in pins:
            instance.append([S("pin"), str(number), [S("uuid"), S(uid())]])
        instance.append(sx.loads(
            f'(instances (project "{self.name}" (path "/{self.root_uuid}" '
            f'(reference "{ref}") (unit 1))))'))
        self.d.append(instance)
        for x, y, nn, left in coords:
            if nn:
                # A short wire places the label clear of the pin number.
                ex = round(x - 5.08 if left else x + 5.08,6)
                self.d.append(sx.loads(f'(wire (pts (xy {x} {y}) (xy {ex} {y})) '
                                      f'(stroke (width 0) (type default)) (uuid {uid()}))'))
                self.label(nn, ex, y)
                if left:
                    child(child(self.d[-1],'effects'),'justify')[1]=S('right')
            else:
                self.d.append(sx.loads(f'(no_connect (at {x} {y}) (uuid {uid()}))'))
        return instance

    def save(self):
        dump(self.d, self.path)


def save_project(b, sch, project, dirname):
    out = ROOT / dirname
    out.mkdir(parents=True, exist_ok=True)
    pretty = out / "ED103.pretty"
    pretty.mkdir(exist_ok=True)
    components = {prop(x,"Reference"):x for x in sch.d if tag(x)=="symbol"}
    for f in b.GetFootprints():
        ref = f.GetReference()
        # Logos do not have schematic instances.
        safe = ref.replace("*", "_")
        f.SetFPID(pcb.LIB_ID("ED103", safe))
        if ref in components:
            f.SetValue(prop(components[ref],"Value"))
            attr=f.GetAttributes()
            if val(components[ref],"in_bom")==S("no"):attr|=pcb.FP_EXCLUDE_FROM_BOM
            else:attr&=~pcb.FP_EXCLUDE_FROM_BOM
            f.SetAttributes(attr)
            prop(components[ref], "Footprint", "ED103:"+safe)
            # Every PCB footprint is matched to its schematic UUID.
            path = pcb.KIID_PATH()
            path.push_back(pcb.KIID(sch.root_uuid))
            path.push_back(pcb.KIID(str(val(components[ref], "uuid"))))
            f.SetPath(path)
        clone = f.Duplicate()
        clone.SetPosition(vec(0,0))
        clone.SetOrientationDegrees(0)
        IO.FootprintSave(str(pretty), clone)
    sch.path = out / (sch.name+".kicad_sch")
    sch.save()
    pcb.SaveBoard(str(out/(sch.name+".kicad_pcb")), b)
    project = copy.deepcopy(project)
    project.setdefault("meta", {})["filename"] = sch.name+".kicad_pro"
    project.setdefault("text_variables", {})["git_hash"] = "ED103TC2 touch v1.0"
    (out/(sch.name+".kicad_pro")).write_text(json.dumps(project,indent=2),encoding="utf-8")
    (out/"fp-lib-table").write_text(
        '(fp_lib_table (version 7) (lib (name "ED103") (type "KiCad") '
        '(uri "${KIPRJMOD}/ED103.pretty") (options "") (descr "Embedded project footprints")))\n',encoding="utf-8")
    # All symbols used by this sheet are embedded, and additionally supplied
    # as an editable project symbol library for the new circuitry.
    groups={}
    for a in sch.libs[1:]:
        c=copy.deepcopy(a)
        if ':' not in c[1]:continue # legacy cache-only alias, not an instantiated lib_id
        libname,c[1]=c[1].split(":",1);groups.setdefault(libname,[]).append(c)
    entries=[]
    for libname,symbols in groups.items():
        dump([S("kicad_symbol_lib"),[S("version"),20231120],[S("generator"),S("kicad_symbol_editor")],*symbols],out/(libname+".kicad_sym"))
        entries.append(f'(lib (name "{libname}") (type "KiCad") (uri "${{KIPRJMOD}}/{libname}.kicad_sym") (options "") (descr "Project symbols"))')
    (out/"sym-lib-table").write_text('(sym_lib_table (version 7)\n'+"\n".join(entries)+')\n',encoding="utf-8")
    return out


def ground_tp4056_pad(b, sch):
    """Tie the TP4056 ESOP-8 exposed pad to ground in both design views."""
    definition = next(x for x in sch.libs if tag(x) == "symbol" and x[1] == "tp4056:TP4056")
    pin_group = next(x for x in definition if tag(x) == "symbol" and x[1] == "TP4056_1_1")
    thermal = next(x for x in pin_group if tag(x) == "pin" and val(x, "number") == "9")
    assert child(thermal, "at")[1:3] == [-12.7, 1.27]
    thermal[1] = S("passive")
    pin_xy = (116.84, 123.19)
    markers = [x for x in sch.d if tag(x) == "no_connect" and tuple(child(x, "at")[1:3]) == pin_xy]
    assert len(markers) == 1
    sch.d.remove(markers[0])
    sch.label("GND", *pin_xy)
    child(child(sch.d[-1], "effects"), "justify")[1] = S("right")
    u11 = next(f for f in b.GetFootprints() if f.GetReference() == "U11")
    thermal_pad = pad(u11, 9)
    assert thermal_pad.GetNetname().startswith("unconnected-(U11-PP-Pad9)")
    thermal_pad.SetNet(net(b, "GND"))
    # A net assignment alone leaves this pad isolated from the surrounding
    # copper. Escape between the adjacent SOIC leads to the grounded pin 3.
    p3x, p3y = pos(pad(u11, 3))
    _, p9y = pos(thermal_pad)
    track(b, [(p3x, p3y), (p3x, round(p9y - 0.9, 3))], "GND", width=0.3)


def mainboard():
    name="ed103tc2-main-v1"
    d=sx.loads((SOURCE/"epdiy-v7.kicad_sch").read_text(encoding="utf-8"))
    d=replace_strings(d,{"epdiy-v7":name,"+22V":"+28V","ESP_USB+":"TOUCH_IRQ",
                         "ESP_USB-":"SD_MOSI","GPIO_3":"SD_MISO","GPIO_46":"SD_CLK"})
    child(d,"paper")[1]="A2"
    title=child(d,"title_block")
    child(title,"title")[1]="ED103TC2 reader / five-key capacitive touch"
    child(title,"rev")[1]="v1.0 prototype"
    child(title,"date")[1]="2026-11-10"
    title.append([S("comment"),2,"Adapted from EPDiy V7 by Valentin Roland; ED103TC2 changes 2026-11-10"])
    sch=Schematic(name,None,d)
    symbols={prop(x,"Reference"):x for x in d if tag(x)=="symbol"}
    changes={"R24":"37.0k 1%", "U8":"ESP32-S3-WROOM-1-N16R8", "U3":"TPS651851RSLR",
             "U6":"ED103TC2 / FH12-40S-0.5SH", "TP1":"+28V",
             "J3":"SD_MOSI / TOUCH_IRQ TEST", "R21":"680k 1%", "R22":"150k 1%",
             "C27":"2.2uF/50V", "C33":"2.2uF/50V", "C29":"100nF/50V",
             "C30":"100nF/50V", "C20":"10nF/50V", "C25":"10nF/50V"}
    for ref,value in changes.items():
        prop(symbols[ref],"Value",value)
        prop(symbols[ref],"LCSC","")
    for ref in ["J4","U10","J6","J2","J7","J3"]:
        child(symbols[ref],"dnp")[1]=S("yes")
    sch.note("NEW: ED103TC2 PERIPHERALS / 3.3V LOGIC ONLY",445,22,1.6)
    sch.note("SD: MISO=GPIO3, MOSI=GPIO19, CLK=GPIO46, CS=GPIO0\nTouch IRQ=GPIO20 (RTC deep-sleep wake).\nNative USB is repurposed; use CH340 UART download.\nGPIO35/36/37 are RESERVED inside N16R8 module.",440,39)
    sch.symbol("J8","TOUCH / JST PH 6",[("1","3V3","3.3V","passive"),("2","GND","GND","passive"),
        ("3","SDA","SDA","passive"),("4","SCL","SCL","passive"),
        ("5","IRQ#","TOUCH_IRQ","passive"),("6","GND","GND","passive")],(465,72),prefix="J")
    sch.symbol("J9","DM3D-SF / microSD SPI",[("1","DAT2",None,"passive"),("2","DAT3/CS","IO0","passive"),
        ("3","CMD/MOSI","SD_MOSI","passive"),("4","VDD","3.3V","passive"),
        ("5","CLK","SD_CLK","passive"),("6","VSS","GND","passive"),
        ("7","DAT0/MISO","SD_MISO","passive"),("8","DAT1",None,"passive"),
        ("9","DETECT",None,"passive"),("10","DETECT_COMMON","GND","passive"),
        ("11","SHELL","GND","passive")],(465,117),prefix="J")
    for ref,value,nn,xy in [("R34","47k","SD_MISO",(465,160)),("R35","47k","SD_MOSI",(525,160)),
                               ("R36","47k","IO0",(465,185))]:
        sch.symbol(ref,value,[("1","1","3.3V","passive"),("2","2",nn,"passive")],xy,prefix="R")
    for ref,value,xy in [("C43","100nF",(525,185)),("C44","10uF/10V",(465,210))]:
        sch.symbol(ref,value,[("1","1","3.3V","passive"),("2","2","GND","passive")],xy,prefix="C")
    sch.symbol("SW1","RESET",[("1","1","EN","passive"),("2","2","GND","passive")],(465,240),prefix="SW")
    sch.symbol("SW2","BOOT",[("1","1","IO0","passive"),("2","2","GND","passive")],(525,240),prefix="SW")
    sch.note("VGH=+28V: R23=1M, R24=37.0k, TPS651851.\nPanel TEST pin34 is tied to EPD_VDD.\nBattery ADC=GPIO1; divider=(680k+150k)/150k=5.533333.\nJ2/J3/J4/J6/J7/U10: optional / DNP for this ED103TC2 build.\nVerify screen FPC contact orientation before first connection.",440,280)
    # Rename through serialization to preserve the routed net identities.
    tmp=ROOT/"tools/main-renamed.kicad_pcb"
    bs=(SOURCE/"epdiy-v7.kicad_pcb").read_text(encoding="utf-8")
    for old,new in {"/+22V":"/+28V","+22V":"+28V","/ESP_USB+":"/TOUCH_IRQ","/ESP_USB-":"/SD_MOSI",
                    "/GPIO_3":"/SD_MISO","/GPIO_46":"/SD_CLK"}.items():
        bs=bs.replace('"'+old+'"','"'+new+'"')
    bt=sx.loads(bs)
    for g in list(bt):
        if tag(g) not in ['gr_line','gr_arc'] or val(g,'layer')!='Edge.Cuts':continue
        a=child(g,'start');z=child(g,'end')
        if tag(g)=='gr_arc' and max(a[2],z[2])<=11.51:bt.remove(g)
        elif tag(g)=='gr_line':
            if abs(a[2]-9.5)<.01 and abs(z[2]-9.5)<.01:bt.remove(g)
            elif abs(a[1]-25)<.01 and abs(z[1]-25)<.01:
                (a if a[2]<z[2] else z)[2]=-10.5
            elif abs(a[1]-125)<.01 and abs(z[1]-125)<.01:
                (a if a[2]<z[2] else z)[2]=-10.5
    bt.append(sx.loads(f'(gr_line (start 25 -10.5) (end 125 -10.5) '
                       f'(stroke (width 0.05) (type solid)) (layer "Edge.Cuts") (tstamp {uid()}))'))
    dump(bt,tmp);b=pcb.LoadBoard(str(tmp));tmp.unlink()
    print('Loaded main board',type(b),flush=True)
    fs={f.GetReference():f for f in b.GetFootprints()}
    ground_tp4056_pad(b, sch)
    for ref,value in changes.items():fs[ref].SetValue(value)
    for ref in ["J4","U10","J6","J2","J7","J3"]:fs[ref].SetAttributes(fs[ref].GetAttributes()|pcb.FP_DNP)
    for ref in ["J1","U3"]:fs[ref].SetAttributes(pcb.FP_THROUGH_HOLE)
    for item in fs['U8'].GraphicalItems():
        if item.GetLayer()==pcb.F_SilkS:item.SetLayer(pcb.F_Fab)
    # Keep all original power/screen routing. Add a peripheral strip above the
    # original top edge, retaining its four mounting holes and antenna cutout.
    print('Outline edited',flush=True)
    j8=fp(b,"Connector_JST","JST_PH_B6B-PH-K_1x06_P2.00mm_Vertical","J8","TOUCH / JST PH 6",(38,-3))
    assign(b,j8,{"1":"3.3V","2":"GND","3":"/SDA","4":"/SCL","5":"/TOUCH_IRQ","6":"GND"})
    j9=fp(b,"Connector_Card","microSD_HC_Hirose_DM3D-SF","J9","DM3D-SF / microSD SPI",(104,-2))
    assign(b,j9,{"2":"/IO0","3":"/SD_MOSI","4":"3.3V","5":"/SD_CLK","6":"GND","7":"/SD_MISO","10":"GND","11":"GND"})
    # Socket shell number is verified from the actual footprint, not assumed.
    for p in j9.Pads():
        if p.GetNumber() not in [str(i) for i in range(1,10)]:p.SetNet(net(b,"GND"))
    r34=fp(b,"Resistor_SMD","R_0603_1608Metric","R34","47k",(87,-5))
    r35=fp(b,"Resistor_SMD","R_0603_1608Metric","R35","47k",(87,-2))
    r36=fp(b,"Resistor_SMD","R_0603_1608Metric","R36","47k",(87,1))
    for f,nname in [(r34,"/SD_MISO"),(r35,"/SD_MOSI"),(r36,"/IO0")]:assign(b,f,{"1":"3.3V","2":nname})
    c43=fp(b,"Capacitor_SMD","C_0603_1608Metric","C43","100nF",(94,6))
    c44=fp(b,"Capacitor_SMD","C_0805_2012Metric","C44","10uF/10V",(90,6))
    for f in [c43,c44]:assign(b,f,{"1":"3.3V","2":"GND"})
    sw1=fp(b,"Button_Switch_SMD","SW_SPST_B3U-1000P","SW1","RESET",(69,-3))
    sw2=fp(b,"Button_Switch_SMD","SW_SPST_B3U-1000P","SW2","BOOT",(77,-3))
    assign(b,sw1,{"1":"/EN","2":"GND"});assign(b,sw2,{"1":"/IO0","2":"GND"})
    # Route new circuitry separately; the checked router is run after netlist
    # synchronization by route_design.py.
    text(b,"ED103TC2 V1.0  |  VGH +28V",(56,4),1)
    text(b,"TOUCH: 1=3V3  2=GND  3=SDA  4=SCL  5=IRQ  6=GND",(55,-8),.8)
    text(b,"RESET",(69,.2),.8);text(b,"BOOT",(77,.2),.8)
    text(b,"ED103TC2 ONLY / CHECK FPC PIN 1",(96,8),.8)
    # Make reference legends readable; touch routing is not allowed near the HV.
    out=save_project(b,sch,json.loads((SOURCE/"epdiy-v7.kicad_pro").read_text()),"mainboard")
    return out


def touchboard():
    name="ed103tc2-touch5-v1"
    sch=Schematic(name,None)
    sch.d.insert(3,sx.loads('(title_block (title "ED103TC2 five-key capacitive panel") '
                           '(date "2026-11-10") (rev "v1.0 prototype") '
                           '(comment 1 "CAP1206-1-SL-TR / I2C 0x28 / 3.3V") '
                           '(comment 3 "License: CC-BY-SA-4.0"))'))
    sch.note("TOUCH5 / 98 x 36 mm / covered electrodes",24,20,1.8)
    sch.note("CS2=PREV, CS3=NEXT, CS4=OK, CS5=BACK, CS6=HOME/WAKE\nCS1 grounded and disabled; active mask=0x3E; standby mask=0x20.\nUse an insulating overlay. No copper/metal behind the five electrodes.\nJ1 pin order is identical to mainboard J8 (straight 1:1 cable).",24,34)
    cap_pins=[("1","NC",None,"no_connect"),("2","CS1","GND","passive"),
      ("3","ALERT#","TOUCH_IRQ","open_collector"),("4","SMDAT","SDA","bidirectional"),
      ("5","SMCLK","SCL","input"),("6","NC",None,"no_connect"),
      ("7","VDD","3.3V","power_in"),("8","GND","GND","power_in"),
      ("9","CS6","KEY_HOME","passive"),("10","CS5","KEY_BACK","passive"),
      ("11","CS4","KEY_OK","passive"),("12","CS3","KEY_NEXT","passive"),
      ("13","CS2","KEY_PREV","passive"),("14","NC",None,"no_connect")]
    sch.symbol("U1","CAP1206-1-SL-TR",cap_pins,(135,84))
    sch.symbol("J1","TOUCH / JST PH 6",[("1","3V3","3.3V","passive"),("2","GND","GND","passive"),
      ("3","SDA","SDA","passive"),("4","SCL","SCL","passive"),
      ("5","IRQ#","TOUCH_IRQ","passive"),("6","GND","GND","passive")],(45,80),prefix="J")
    for i,(nn,xy) in enumerate([("SDA",(45,125)),("SCL",(90,125)),("TOUCH_IRQ",(135,125))],1):
        sch.symbol("R"+str(i),"4.7k",[("1","1","3.3V","passive"),("2","2",nn,"passive")],xy,prefix="R")
    for i,(value,xy) in enumerate([("100nF",(45,150)),("1uF/10V",(90,150))],1):
        sch.symbol("C"+str(i),value,[("1","1","3.3V","passive"),("2","2","GND","passive")],xy,prefix="C")
    keys=[("PREV","KEY_PREV"),("NEXT","KEY_NEXT"),("OK","KEY_OK"),("BACK","KEY_BACK"),("HOME/WAKE","KEY_HOME")]
    for i,(label,nn) in enumerate(keys,1):
        sch.symbol("E"+str(i),label,[("1","ELECTRODE",nn,"passive")],(215,50+i*20),prefix="E")
    # Explicit supply flags: cable connector itself remains passive.
    for i,nn in enumerate(["3.3V","GND"],1):
        inst=sch.symbol("#FLG0"+str(i),"PWR_FLAG",[("1","SUPPLY",nn,"power_out")],(135,152+i*13),prefix="#FLG")
        child(inst,"on_board")[1]=S("no");child(inst,"in_bom")[1]=S("no")
    b=pcb.BOARD();b.GetDesignSettings().SetCopperLayerCount(2)
    rect_edge(b,0,0,98,36)
    u=fp(b,"Package_SO","SOIC-14_3.9x8.7mm_P1.27mm","U1","CAP1206-1-SL-TR",(55,26),90)
    assign(b,u,{p[0]:p[2] for p in cap_pins if p[2]})
    j=fp(b,"Connector_JST","JST_PH_B6B-PH-K_1x06_P2.00mm_Vertical","J1","TOUCH / JST PH 6",(9,27))
    assign(b,j,{"1":"3.3V","2":"GND","3":"/SDA","4":"/SCL","5":"/TOUCH_IRQ","6":"GND"})
    # Give all local schematic labels their root-sheet slash prefix.
    for p in u.Pads():
        nn=p.GetNetname()
        if nn and nn not in ["GND","3.3V"]:p.SetNet(net(b,"/"+nn))
    for i,(nn,x) in enumerate([("/SDA",25),("/SCL",30),("/TOUCH_IRQ",35)],1):
        f=fp(b,"Resistor_SMD","R_0603_1608Metric","R"+str(i),"4.7k",(x,30),90)
        assign(b,f,{"1":"3.3V","2":nn})
    for i,(value,x) in enumerate([("100nF",40),("1uF/10V",44)],1):
        f=fp(b,"Capacitor_SMD","C_0603_1608Metric","C"+str(i),value,(x,30),90)
        assign(b,f,{"1":"3.3V","2":"GND"})
    for i,((label,nn),x) in enumerate(zip(keys,[11,30,49,68,87]),1):
        f=pcb.FOOTPRINT(b);f.SetReference("E"+str(i));f.SetValue(label);f.SetPosition(vec(x,11));b.Add(f)
        p=pcb.PAD(f);p.SetNumber("1");p.SetShape(pcb.PAD_SHAPE_CIRCLE);p.SetAttribute(pcb.PAD_ATTRIB_SMD)
        p.SetSize(vec(14,14));p.SetPosition(vec(x,11))
        layers=pcb.LSET();layers.AddLayer(pcb.F_Cu);p.SetLayerSet(layers) # copper under soldermask; NO paste or exposed pad
        p.SetNet(net(b,"/"+nn));f.Add(p)
        f.SetAttributes(pcb.FP_SMD)
        f.Reference().SetVisible(False);f.Value().SetVisible(False)
        text(b,label,(x,11),1.1)
        # Sensor-side fanout: the five contiguous upper pins map monotonically
        # to the five electrodes, avoiding crossings near the sensitive inputs.
        source=pad(u,{1:13,2:12,3:11,4:10,5:9}[i])
        sx_,sy_=pos(source)
        # Nested horizontal fanouts stay below the CAP1206 and above the
        # adjacent 14 mm electrodes, so each key avoids its neighbors.
        bend={1:20.8,2:19.8,3:18.8,4:21.1,5:22.2}[i]
        track(b,[(sx_,sy_),(sx_,bend),(x,bend),(x,11)],"/"+nn,width=.2)
    for i,xy in enumerate([(3,3),(95,3),(3,33),(95,33)],1):
        f=fp(b,"MountingHole","MountingHole_2.2mm_M2","H"+str(i),"M2 NPTH",xy)
        f.Reference().SetVisible(False)
        inst=sch.symbol("H"+str(i),"M2 NPTH",[],(10+i*32,192),prefix="H")
        child(inst,'in_bom')[1]=S('no')
    text(b,"TOUCH5  V1.1  3.3V  I2C 0x28",(76,27),.9)
    text(b,"1:3V3 2:GND 3:SDA 4:SCL 5:IRQ 6:GND",(27,23),.7)
    text(b,"INSULATING OVERLAY / KEEP METAL AND COPPER AWAY FROM KEYS",(49,2),.65)
    template=(SOURCE/"epdiy-v7.kicad_pro")
    if not template.is_file():
        template=ROOT/"touchboard"/(name+".kicad_pro")
    out=save_project(b,sch,json.loads(template.read_text()),"touchboard")
    return out


def main():
    ROOT.mkdir(exist_ok=True)
    out=[mainboard(),touchboard()]
    shutil.copy2(UPSTREAM/"LICENSE",ROOT/"LICENSE")
    revision=subprocess.check_output(["git","-C",str(UPSTREAM),"rev-parse","HEAD"],text=True).strip()
    (ROOT/"UPSTREAM.json").write_text(json.dumps({"repository":"https://github.com/vroland/epdiy-hardware",
        "commit":revision,"base":"epdiy-v7", "third_party_epdiy_modify_used":False,
        "kicad":pcb.Version(),"date":"2026-11-10"},indent=2),encoding="utf-8")
    for directory in out:
        sfile=next(directory.glob("*.kicad_sch"))
        subprocess.run([str(CLI),"sch","export","netlist","--format","kicadxml","-o",str(directory/"netlist.xml"),str(sfile)],check=True)
    print("Generated",*[str(p) for p in out],sep="\n")


if __name__=="__main__":main()
