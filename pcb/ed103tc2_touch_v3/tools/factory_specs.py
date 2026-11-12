"""Generate per-reference procurement requirements from the exported EDA BOM."""
import csv,re
from pathlib import Path
ROOT=Path(__file__).resolve().parents[1]
high25={'C1','C7','C8','C24','C26','C28','C31'}
def spec(board,r):
    ref,v=r['Reference'],r['Value']
    if ref.startswith('R'):
        return '同阻值、同封装，±1%；0603 ≥0.1W、0402 ≥0.0625W；工作电压≥50V。R24 必须37.0kΩ；R37为背面0Ω隔离电阻。'
    if ref.startswith('C'):
        if ref=='C17' and board=='mainboard':return '100µF钽电容，≥6.3V，3528-15，极性与原封装一致；不得直接换普通陶瓷。核对实际器件高度、ESR及浪涌规格。'
        if 'pF' in v:return '同容量及封装，C0G/NP0，≥25V，±5%；晶振负载用，不得换X5R/X7R。'
        rating=50 if '/50V' in v else 25 if '/25V' in v or (board=='mainboard' and ref in high25) else 10
        return f'同容量及封装，耐压≥{rating}V，±20%或更好；高压区用X7R，其余X5R/X7R。电源电容须核对偏压后有效容量；不得使用Y5V/Z5U。'
    if ref in ['L1','L2'] and board=='mainboard':return '首批保留BOM列明的太诱型号；缺料时按电感量、焊盘、额定/饱和电流、DCR与高度另核，不随意换。'
    return '按BOM明确型号采购；其它型号需逐脚及机械尺寸核对。连接器线端须配套并确认线序。'
lines=['# 工厂逐位号采购规格（V2）','','允许工厂在下列边界内选用厚声、国巨、风华、三星、村田等正规渠道常规阻容。无需用户逐个选择品牌。继承料号供查找参考，不代表已核实实时库存。芯片、连接器和电感首批按明确型号。','','电容的标称容量与额定耐压不能代替直流偏压曲线。C27/C33以及高压4.7µF电容若换料，工厂需提供型号，由设计方核对有效容量；无法提供时保留原型号。','','| 板 | 位号 | 数值 | 封装 | 最低采购要求 |','|---|---|---|---|---|']
for board in ['mainboard','touchboard']:
    with (ROOT/board/'assembly_bom.csv').open(encoding='utf-8-sig',newline='') as f:
        for r in csv.DictReader(f):
            pkg=r['Package_description'].split(',')[0]
            lines.append('| '+' | '.join([board,r['Reference'],r['Value'],pkg,spec(board,r)])+' |')
(ROOT/'FACTORY_BOM_SPEC.md').write_text('\n'.join(lines)+'\n',encoding='utf-8')
