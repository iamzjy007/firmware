from pathlib import Path
import tempfile,os,runpy,sys
for h in (sys.stdout,sys.stderr):
    h.reconfigure(encoding='utf-8',errors='replace')
base=Path(r'D:\CodexTemp')
base.mkdir(exist_ok=True)
if not base.is_dir(): raise SystemExit('D 盘临时目录不可用，未连接设备。')
with tempfile.TemporaryDirectory(prefix='V7-local-',dir=base) as f:
    tmp=Path(f)/'isolated-temp'
    tmp.mkdir()
    for v in ('TEMP','TMP','TMPDIR'):os.environ[v]=str(tmp)
    tempfile.tempdir=str(tmp)
    runpy.run_path(str(Path(__file__).with_name('probe.py')),run_name='__main__')

