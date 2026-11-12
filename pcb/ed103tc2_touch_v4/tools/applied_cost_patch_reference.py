from pathlib import Path
import shutil,re,json,math
import pcbnew as p
src=Path(r'D:\private\book\ebook\bible\epdiy\firmware\pcb\ed103tc2_touch_v3')
dst=src.with_name('ed103tc2_touch_v3_cost')
assert not dst.exists(), 'Refuse to overwrite existing cost revision'
shutil.copytree(src,dst,ignore=shutil.ignore_patterns('build','__pycache__','*.lck'))
for name in ['release.py','package_sources.py','pack_factory.py']:
    f=dst/'tools'/name
    s=f.read_text(encoding='utf-8').replace('ed103tc2_touch_v3_prototype_sources.zip','ed103tc2_touch_v3_cost_prototype_sources.zip').replace('ED103TC2_V3_FACTORY_QUOTE.zip','ED103TC2_V3_COST_FACTORY_QUOTE.zip')
    if name=='pack_factory.py':s=s.replace("['FACTORY_HANDOFF.md'","['COST_REDUCTION.md','FACTORY_HANDOFF.md'")
    f.write_text(s,encoding='utf-8')
pcb=dst/'mainboard/ed103tc2-main-v1.kicad_pcb'
b=p.LoadBoard(str(pcb));f=b.FindFootprintByReference('U3')
changed=0
for a in f.Pads():
    if a.GetAttribute()==p.PAD_ATTRIB_PTH and p.ToMM(a.GetDrillSize().x)<.3:
        a.SetDrillSize(p.VECTOR2I(p.FromMM(.3),p.FromMM(.3)))
        a.SetSize(p.VECTOR2I(p.FromMM(.6),p.FromMM(.6)));changed+=1
assert changed==25
for t in b.GetDrawings():
    if isinstance(t,p.PCB_TEXT) and 'V3.0' in t.GetText():t.SetText(t.GetText().replace('V3.0','V3.1'))
p.ZONE_FILLER(b).Fill(b.Zones());p.SaveBoard(str(pcb),b)
# Copper thickness is a fabrication constraint, not present in Gerber geometry.
s=pcb.read_text(encoding='utf-8')
for layer in ['In1.Cu','In2.Cu']:
    s,n=re.subn(r'(\(layer "'+layer+r'"\s+\(type "copper"\)\s+\(thickness )0\.035(\))',r'\g<1>0.0175\2',s);assert n==1
# Retain 1.6 mm nominal overall; dielectric split is indicative, factory standard stack permitted.
s=s.replace('(thickness 0.48)','(thickness 0.4916667)').replace('(copper_finish "None")','(copper_finish "OSP")')
pcb.write_text(s,encoding='utf-8')
lib=dst/'mainboard/ED103.pretty/U3.kicad_mod'
fl=p.FootprintLoad(str(lib.parent),'U3')
for a in fl.Pads():
    if a.GetAttribute()==p.PAD_ATTRIB_PTH and p.ToMM(a.GetDrillSize().x)<.3:
        a.SetDrillSize(p.VECTOR2I(p.FromMM(.3),p.FromMM(.3)));a.SetSize(p.VECTOR2I(p.FromMM(.6),p.FromMM(.6)))
p.FootprintSave(str(lib.parent),fl)
note='''# V3.1 常规工艺降本版（2026-11-12）

本目录由 V3 复制，电路连接和布局不变，主板丝印 V3.1。不要混用旧 Gerber。

主板下单：4层、100×75 mm、1.6 mm，外层1 oz、内层0.5 oz，OSP，最小孔径0.3 mm；无阻抗要求。层序 F.Cu/In1.Cu/In2.Cu/B.Cu。使用工厂常规四层叠层，文件介质分配为示意，不要求定制压合。

U3 的25个散热孔从0.254 mm改为0.3 mm，圆焊盘从0.508 mm改为0.6 mm；中心间距0.7874 mm，孔数与位置保留，最小焊环0.15 mm。同步修改本地封装。焊盘内散热孔应由工厂确认锡膏、漏锡与空洞工艺，不要求昂贵的树脂塞孔电镀盖帽。

内层保留GND、VIN、3.3V覆铜与原有电源走线。半盎司铜电阻约为一盎司的两倍；按17.5µm铜、0.5mm宽、50mm长、20°C计算约0.10Ω，0.5A时约50mV/25mW，1A时约100mV/100mW。这是保守串联线段估算，不是整板仿真；实际还受覆铜并联、孔铜、温升和瞬态影响。U12的2A额定值不代表整板已验证可持续2A。首件必须测最低电池电压下WiFi+全屏刷新时VIN/3.3V压降、复位和温升。

OSP为平整可焊表面，适合及时贴装的样机；余下裸板密封保存并尽快焊接，避免手摸焊盘、长时间暴露及反复返修。OSP并不保证SMT总价最低：嘉立创2026-08-25官方答复为经济型OSP暂不支持四层板；最终以当前订单可选产线与合并报价为准。需要对比OSP+标准型与其它表面处理+可选产线总价。主板底面R37仍需贴装，未改为单面板。

原V3所有待实机验证项仍保留，尤其屏座试插/1脚、VCOM设置、高压负载能力、关机电流与充电、USB隔离和TF断电写入。

本目录只对成品PCB/本地U3封装应用降本补丁。不要直接运行历史finish_v3.py重建，它会从V2基线恢复旧工艺；重新生成须重新应用本次孔径与叠层改动并完整验证。
'''
(dst/'COST_REDUCTION.md').write_text(note,encoding='utf-8')
for fn in ['README.md','FACTORY_HANDOFF.md']:
    fp=dst/fn;old=fp.read_text(encoding='utf-8');fp.write_text('> 当前为 V3.1 降本版：外层1oz / 内层0.5oz / OSP / 最小孔径0.3mm。制造参数以 COST_REDUCTION.md 为准；板上V3.1。\n\n'+old.replace('板上V3.0','板上V3.1'),encoding='utf-8')
shutil.copy2(Path(__file__),dst/'tools/applied_cost_patch_reference.py')
print(dst)
