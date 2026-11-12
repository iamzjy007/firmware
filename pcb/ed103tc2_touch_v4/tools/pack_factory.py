"""Create a quote/DFM handoff from checked EDA manufacturing exports."""
import csv,json,zipfile,hashlib,shutil
from pathlib import Path
ROOT=Path(__file__).resolve().parents[1]
state=json.loads((ROOT/'VALIDATION.json').read_text(encoding='utf-8'))
assert all(all(v[k]==0 for k in ['erc','drc','unconnected','schematic_parity']) for v in state['boards'].values())
targets={}
for board in ['mainboard','touchboard']:
    for name in ['assembly_bom.csv','assembly_pos.csv']:
        p=ROOT/board/name;targets[f'{board}/{name}']=p
    for p in (ROOT/board).glob('*-gerbers.zip'):targets[f'{board}/{p.name}']=p
for name in ['README.md','MANUFACTURING_HOLD.txt','PANEL_EXTENSION_CONTRACT.json','COST_REDUCTION.md','FACTORY_HANDOFF.md','POWER_SWITCH_V3.md','FACTORY_BOM_SPEC.md','PROCUREMENT_CANDIDATES.csv','VALIDATION.json','SHA256.json','QUICK_BUTTON_PROTOTYPE.md','BATTERY_AND_PANEL_SETUP.md']:
    targets[name]=ROOT/name
targets['mainboard/mechanical-interface.dxf']=ROOT/'mainboard/mechanical-interface.dxf'
for name in ['preview-mechanical.svg','preview-mechanical.png']:
    targets['mainboard/'+name]=ROOT/'mainboard'/name
targets['reference_drawings/C2856837-recovered.pdf']=ROOT/'references/C2856837-recovered.pdf'
with zipfile.ZipFile(ROOT.parent/'ED103TC2_V4_FACTORY_QUOTE.zip','w',zipfile.ZIP_DEFLATED) as z:
    for name,p in targets.items():z.write(p,name)
    hashes={n:hashlib.sha256(p.read_bytes()).hexdigest() for n,p in targets.items()}
    z.writestr('PACKAGE_SHA256.json',json.dumps(hashes,indent=2))
print('Factory quote/DFM package ready; hardware sample confirmation still required.')
