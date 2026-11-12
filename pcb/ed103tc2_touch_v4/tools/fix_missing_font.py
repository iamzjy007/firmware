"""Use KiCad's built-in stroke font for inherited branding text."""
from pathlib import Path
import shutil

def fix(path):
    old=path.read_text(encoding='utf-8')
    new=old.replace('(face "Noto Sans")','')
    if old!=new:
        backup=path.with_suffix(path.suffix+'.before_fontfix')
        if not backup.exists():shutil.copy2(path,backup)
        path.write_text(new,encoding='utf-8')
        print('Fixed',path)

if __name__=='__main__':
    base=Path(__file__).resolve().parents[2]
    for version in ['ed103tc2_touch_v1','ed103tc2_touch_v2']:
        fix(base/version/'mainboard/ed103tc2-main-v1.kicad_pcb')
