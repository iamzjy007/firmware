"""Make local review-only bundles. No factory outputs, device logs or waveform files."""
from pathlib import Path
from zipfile import ZipFile, ZIP_DEFLATED
import hashlib
import shutil
import sys
from audit import OUT, require

def bundle(path, names, note):
    path.mkdir(exist_ok=True,parents=True)
    for name in names:
        shutil.copyfile(OUT/name,path/name)
    (path/'先读我.txt').write_text(note+'\n仅供工程评审。未授权制板、贴装、接屏、充电、开模或生产。\n',
                                     encoding='utf-8-sig')
    approved=names+['先读我.txt']
    if path.name=='fit':
        approved+=['P18D1_outline_only.stl','P18D1_S_fit_only.step','P18D1_S_reference.step','nominal.csv',
                   'M05C_S.stl','M05C_S.step']+[x+'.step' for x in 'M01 M02 M03 M04 M07B M08B M09B'.split()]
    with ZipFile(path.with_suffix('.zip'),'w',compression=ZIP_DEFLATED) as z:
        for name in approved:
            z.write(path/name,name)
    with ZipFile(path.with_suffix('.zip')) as z:
        require(z.testzip() is None and set(z.namelist())==set(approved),'bad archive')
    print(path.name,len(approved),'checked')

if __name__=='__main__':
    dest=Path(sys.argv[1])
    bundle(dest/'fit', ['定位孔与长孔.csv','移位件名义间隙.csv'],
           '普通款无电试装，单位 mm，1:1。先试 P18D1_outline_only.stl 板框和四孔，复测孔距 95 × 50，再试 M05C_S。'
           'STEP 和同名 STL 只选其一。M01–M04、M07B–M09B 为已有共用件，缺件才打。'
           'P18D1_S_fit_only 是总装参考，P18D1_S_reference 是装件板参考，都不要整件打印。'
           '先验 J1、SW3、TF、七键线束和 J80，再用假排线验证触点面与 U6 锁耳。名义距离不含公差。')
    bundle(dest/'E_review',['E_装配复核.csv','E全部留空.csv','隔离版留空.csv','七键线束.csv',
                            '测试点.csv','U6逐线复核.csv','主控与扩展器.csv','底焊盘与钢网.csv',
                            '定位孔与长孔.csv','屏侧时序空表.csv','电源故障记录.csv'],
           'P18D1 E 版内部复核。399 装、58 留空。隔离版留空.csv 只列与 S 相差的 11 位。'
           '核 U16.49 和 U16.22 接 VN_BASE，U11.25 接地。请确认过孔、阻焊与钢网公差。'
           'J18 不装，禁止混接按键。禁止连接真电池和真屏，4.35 V 锁定。量测空表另存后填写。')
    bundle(dest/'S_RFQ',['普通版询价空表.csv','S_装配复核.csv','底焊盘与钢网.csv','定位孔与长孔.csv'],
           'P18D1 S 普通款。仅询价，非首装。核 410 装件、161 组物料，百板与千板分别报单颗含税人民币单价。'
           '请填写来源和日期，替代料、MOQ、交期、板费、钢网、贴装、检测、损耗和运费另列。另询 E 五板的费用。')
    with (dest/'SHA256SUMS.txt').open('w',encoding='ascii') as f:
        for name in ['fit.zip','E_review.zip','S_RFQ.zip']:
            f.write(hashlib.sha256((dest/name).read_bytes()).hexdigest()+'  '+name+'\n')
