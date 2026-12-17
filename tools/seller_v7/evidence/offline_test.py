"""Offline ROM, PSRAM, Flash and serial fixtures; never opens a hardware port."""
from pathlib import Path
import shutil,sys,io,contextlib,hashlib,json,os,zlib,tempfile
sys.path.insert(0,str(Path(__file__).resolve().parents[1]))
import probe as v
from esptool.targets.esp32s3 import ESP32S3ROM
from types import SimpleNamespace as Ns
from unittest.mock import patch
v.check_images()
ok=[]
def declined(f,what):
    try:f()
    except RuntimeError:ok.append(what)
    else:raise AssertionError(what)
class Mock:
    CHIP_NAME='ESP32-S3';secure_download_mode=False;IS_STUB=False;ESP_RAM_BLOCK=0x1800
    FLASH_SECTOR_SIZE=0x1000;FLASH_WRITE_SIZE=0x4000;WRITE_FLASH_ATTEMPTS=1;BOOTLOADER_FLASH_OFFSET=0;IMAGE_CHIP_ID=9
    def __init__(self):
        self.FLASH=bytearray(os.urandom(v.N));self.writes=[]
        self.FLASH[:14]=v.artifact('V7_FLASH.bin')[:14]
        self.FLASH[0x8000:0x8c00]=v.artifact('layout.ref')
        self.FLASH[v.APP:v.APP+len(v.artifact('V7_FLASH.bin'))]=v.artifact('V7_FLASH.bin')
        self.mac=b'\x01\x02\x03\x04\x56\x78';self.blocks=[]
        self.crypt=0; self.secure=False
    def get_security_info(self):return dict(chip_id=9,flash_crypt_cnt=self.crypt,parsed_flags={'SECURE_BOOT_EN':self.secure,'SECURE_DOWNLOAD_ENABLE':False})
    def read_mac(self):return tuple(self.mac)
    def get_secure_boot_enabled(self):return self.secure
    def get_flash_encryption_enabled(self):return self.crypt==1
    def get_encrypted_download_disabled(self):return False
    def flash_spi_attach(self,a):assert a==0
    def get_chip_revision(self):return 2
    def get_psram_cap(self):return 1
    def flash_id(self):return 0x1840ef
    def read_flash(self,a,n):return bytes(self.FLASH[a:a+n])
    def flash_md5sum(self,a,n):return v.md(self.FLASH[a:a+n])
    def mem_begin(self,s,blocks,n,addr):
        self.blocks.append((addr,s,bytearray()))
    def mem_block(self,b,seq):
        assert seq*self.ESP_RAM_BLOCK==len(self.blocks[-1][2])
        self.blocks[-1][2].extend(b)
    def mem_finish(self,entry):
        assert 0x40370000<=entry<0x403e0000
    def flash_defl_begin(self,n,compressed,a,encrypted_write=False):
        assert not encrypted_write and a in (v.APP,v.OT)
        self.writes.append((a,n));self.z=zlib.decompressobj();self.at=a;self.rem=n
        return (compressed+self.FLASH_WRITE_SIZE-1)//self.FLASH_WRITE_SIZE
    def flash_defl_block(self,b,seq,timeout):
        c=self.z.decompress(b)
        self.rem-=len(c)
        assert self.rem>=0
        self.FLASH[self.at:self.at+len(c)]=c;self.at+=len(c)
    def flash_defl_finish(self,**kw):
        assert self.rem==0 and not kw['reboot']
class Stream:
    def __init__(self,s):self.lines=iter(s.encode().splitlines())
    def readline(self):return next(self.lines)
def test(d):
    m=Mock();id=v.identify(m);ok.append('S3 id and eFuse flags')
    m.crypt=1;declined(lambda:v.identify(m),'flash encryption blocked')
    m.crypt=0;m.secure=True;declined(lambda:v.identify(m),'secure boot blocked')
    m.secure=False
    m.secure_download_mode=True;declined(lambda:v.identify(m),'secure download blocked')
    m.secure_download_mode=False
    with patch.object(m,'get_psram_cap',return_value=2):declined(lambda:v.identify(m),'wrong PSRAM blocked')
    with patch.object(m,'flash_id',return_value=0x1740ef):declined(lambda:v.identify(m),'wrong Flash capacity blocked')
    original=bytes(m.FLASH)
    v.cmds.load_ram(m,Ns(filename=io.BytesIO(v.artifact('V7_RAM.bin'))))
    assert len(m.blocks)==3 and all(n==len(block)for addr,n,block in m.blocks) and not m.writes
    ok.append('real esptool load_ram protocol into 3 mock RAM segments; no Flash writes')
    m.IS_STUB=True
    p=v.backup(m,id,d)
    p,b=v.latest(d,id);assert b==original;ok.append('full 16 MiB round trip')
    declined(lambda:v.latest(d,{**id,'mac':'deadbeefcafe'}),'different board blocked')
    f=p/'original_16MiB.bin';f.write_bytes(b[:255]);declined(lambda:v.latest(d,id),'damaged backup blocked');f.write_bytes(b)
    declined(lambda:v.write_ranges(m,[(0,original)]),'bootloader write blocked')
    m.FLASH[0x8001]^=1;declined(lambda:v.do_flash(m,id,d,p,b),'layout mismatch blocked');m.FLASH[0x8001]^=1
    m.FLASH[0xa000]^=1;declined(lambda:v.do_flash(m,id,d,p,b),'stale backup blocked');m.FLASH[0xa000]^=1
    with patch('builtins.input',return_value='NO'):
        declined(lambda:v.do_flash(m,id,d,p,b),'wrong confirmation blocked')
    assert not m.writes
    with patch('builtins.input',return_value='FLASH-5678'):
        v.do_flash(m,id,d,p,b)
    assert m.writes==[(v.APP,v.APP_SIZE),(v.OT,v.OT_SIZE)]
    assert m.FLASH[:v.OT]==b[:v.OT] and m.FLASH[0x11000:v.APP]==b[0x11000:v.APP] and m.FLASH[0x58000:]==b[0x58000:]
    ok.append('esptool write_flash compressed protocol, only expected windows')
    declined(lambda:v.backup(m,id,d),'pending backup locked')
    with patch('builtins.input',return_value='RESTORE-5678'):v.restore(m,id,d,p,b)
    assert bytes(m.FLASH)==original and not (d/'pending.json').exists();ok.append('restore matches initial bytes')
    with patch('builtins.input',return_value='FLASH-5678'),patch.object(m,'flash_defl_block',side_effect=RuntimeError('loss')):
        declined(lambda:v.do_flash(m,id,d,p,b),'interrupted Flash retains pending record')
    m.FLASH[v.APP:v.APP+0x2000]=b'\xff'*0x2000
    with patch('builtins.input',return_value='RESTORE-5678'):v.restore(m,id,d,p,b)
    assert bytes(m.FLASH)==original;ok.append('interrupted sector repair')
    log="""QY,SELLER_V7,RAM,GPIO46=LOW,PSRAM=8388608,UART=115200
QY,phases=1024,peak_refill_ticks=44000,phase_max_ticks=2900000,observed_rearm_ticks=1600
QY,elapsed_ms=22500,GPIO46=LOW
QY,internal_test=OK,physical_timing=NOT_TESTED"""
    for s,r in [(log,'PASS_INTERNAL'),(log.replace('44000','46700'),'MARGIN_LOW'),(log.replace('1024','5'),'FAIL_OR_INCOMPLETE'),(log.replace('LOW\nQY,internal','ERROR\nQY,internal'),'GUARD_STOP'),('QY,STOP,PSRAM','GUARD_STOP'),('Brownout detector','FAULT')]:
        m._port=Stream(s);assert v.capture(m,p,'RAM')==r;ok.append('serial case '+r)
with tempfile.TemporaryDirectory(dir=os.environ['TMP'])as q:
    with contextlib.redirect_stdout(io.StringIO()):test(Path(q))
print('OFFLINE ONLY: PASS',len(ok));print('\n'.join(ok))

