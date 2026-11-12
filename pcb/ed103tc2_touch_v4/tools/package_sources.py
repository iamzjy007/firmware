"""Refresh the V3 source archive after documentation/previews are updated."""
from pathlib import Path
import zipfile
ROOT=Path(__file__).resolve().parents[1]
with zipfile.ZipFile(ROOT.parent/'ed103tc2_touch_v4_prototype_sources.zip','w',zipfile.ZIP_DEFLATED) as z:
    for p in sorted(ROOT.rglob('*')):
        if not p.is_file():continue
        rel=p.relative_to(ROOT)
        if any(x in ['build','__pycache__','references'] for x in rel.parts):continue
        if p.name in ['sdkconfig.old','drc-before-routing.json']:continue
        if p.suffix in ['.pyc','.bak','.kicad_prl','.lck','.before_fontfix']:continue
        z.write(p,str(Path(ROOT.name)/rel))
print('V3 source archive refreshed')
