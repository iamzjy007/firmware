"""Local V7 bench workflow, esptool 4.12.0. Never write flash in port, inspect, backup, ram or check mode."""
from pathlib import Path
from contextlib import contextmanager
from types import SimpleNamespace
import sys, os, hashlib, json, time, argparse, io, re, shutil, tempfile
import esptool
from serial.tools import list_ports
from esptool import cmds

ROOT=Path(__file__).resolve().parent
ARCHIVE=Path(r'D:\CodexProjects\栖页_卖家板实测')
N=16*1024*1024
APP=0x20000
OT=0xf000
OT_SIZE=0x2000
APP_SIZE=0x38000
EXPECTED={
 'V7_RAM.bin':'47f6caac75ab772fb5d7d60d4197fe03b68777e5e401924a4e66a6753459f075',
 'V7_FLASH.bin':'df658dc8e352a8fe5fa0ddbc5e98af28eb5a0b2f3352775f6886f62436f9bca3',
 'layout.ref':'f1572c83b8e4718acde1887b9238701bc7a53f03afd086330432a3148b8165a3'}
def require(ok,reason):
    if not ok:raise RuntimeError(reason)
def sha(data):return hashlib.sha256(data).hexdigest()
def md(data):return hashlib.md5(data).hexdigest()
def stamp():return time.strftime('%Y%m%d-%H%M%S')+'-'+str(int.from_bytes(os.urandom(8),'big'))
def durable(p,b):
    with p.open('xb')as f:
        f.write(b); f.flush();os.fsync(f.fileno())
def note(p,m):durable(p,json.dumps(m,ensure_ascii=False,indent=2).encode())
def data(p):return json.loads(p.read_text(encoding='utf8'))
def artifact(name):
    x=(ROOT/'images'/name).read_bytes()
    require(sha(x)==EXPECTED[name],'镜像校验不符。请重新解压原工具包。')
    return x
def check_images():
    require(esptool.__version__=='4.12.0','请使用随包启动器指定的 esptool 4.12.0。')
    for name in EXPECTED:
        z=artifact(name)
        if not name.endswith('.bin'):continue
        image=cmds.LoadFirmwareImage('ESP32-S3',io.BytesIO(z))
        require(image.chip_id==9 and image.checksum==image.calculate_checksum(),'镜像类型或校验和不符')
        if 'RAM' in name:
            require(0x40370000<=image.entrypoint<0x403e0000 and all(
                any(st<=s.addr<s.addr+len(s.data)<=end for st,end in
                   ((0x3fc88000,0x3fcf0000),(0x40370000,0x403e0000))) for s in image.segments),'非纯片内 RAM 镜像')
        else:require((len(z)+4095)//4096*4096==APP_SIZE,'写入边界不符')
def usb_ports():
    return [p for p in list_ports.comports() if p.vid==0x1a86 and p.pid in (0x7523,0x7522)]
def listall():
    candidates={p.device for p in usb_ports()}
    for p in list_ports.comports():
        print(p.device,p.description,'[CH340 候选]' if p.device in candidates else '[不自动使用]')
    if not candidates: print('没有检测到卖家板 CH340/CH340K。请先核对 USB 数据线、驱动和设备管理器。')
def identify(esp):
    require(esp.CHIP_NAME=='ESP32-S3' and not esp.secure_download_mode and not esp.IS_STUB,'不是正常 S3 ROM 下载模式。重新进入下载模式，勿强刷。')
    si=esp.get_security_info()
    flags=si['parsed_flags']
    require(si['chip_id']==9 and not flags['SECURE_DOWNLOAD_ENABLE'],'受限下载模式，停止。')
    require(not flags['SECURE_BOOT_EN'] and not esp.get_secure_boot_enabled(),'检测到安全启动，停止。')
    require(not (int(si['flash_crypt_cnt']).bit_count()&1) and not esp.get_flash_encryption_enabled(),'检测到 Flash 加密，停止。')
    mac=bytes(esp.read_mac()).hex()
    require(len(mac)==12 and mac not in ('0'*12,'f'*12),'无法确认芯片身份')
    require(esp.get_psram_cap()==1,'模块读数不符合内置 8 MB PSRAM 的 S3R8。请核对丝印。')
    esp.flash_spi_attach(0)
    require(cmds.detect_flash_size(esp)=='16MB','实际 Flash 未识别为 16 MB，停止。')
    ident={'chip':esp.CHIP_NAME,'mac':mac,'flash_id':esp.flash_id(),'size':N,'rev':esp.get_chip_revision()}
    print('ESP32-S3 / Flash 16 MB / eFuse PSRAM 8 MB / 未启用安全启动或 Flash 加密 / MAC 尾号',mac[-4:])
    return ident
@contextmanager
def openboard(args):
    port=args.port.upper()
    require(re.fullmatch('COM[1-9][0-9]*',port) and port in {p.device.upper() for p in usb_ports()},'串口不是在线的 CH340/CH340K，请重新列举端口。')
    print('请确保屏、转接线、TF 卡、电池均已在断电状态取下，板型为 GPIO46 低电平关屏的卖家 V7。')
    print('打开',port,'，将复位到下载模式。',flush=True)
    rom=esptool.detect_chip(port=port,baud=115200,connect_mode='no_reset' if args.manual else 'default_reset',connect_attempts=3)
    try:
        ident=identify(rom)
        yield rom,ident
    finally:rom._port.close()
def stub(rom,args):
    dev=rom.run_stub()
    dev.WRITE_FLASH_ATTEMPTS=1  # never reconnect to a potentially different port during a write
    if args.baud!=115200:dev.change_baud(args.baud)
    dev.flash_set_parameters(N)
    return dev
def chip_digest(dev):
    return dev.flash_md5sum(0,N).lower()
def compare(dev,buf):
    return chip_digest(dev)==md(buf)
def latest(folder,ident):
    manifest=folder/'latest.json'
    require(manifest.is_file(),'本机还没有这块板的已验证备份，先运行 backup。')
    ref=data(manifest)
    slot=ref['run']
    require(re.fullmatch(r'\d{8}-\d{6}-\d+',slot),'备份编号异常')
    p=folder/slot
    meta=data(p/'verified.json')
    require(meta['id']==ident and ref['sha256']==meta['sha256'],'芯片或本地备份记录不匹配，停止。')
    b=(p/'original_16MiB.bin').read_bytes()
    require(len(b)==N and sha(b)==meta['sha256'] and md(b)==meta['device_md5'],'备份文件长度或哈希错误，停止。')
    return p,b
def backup(dev,ident,folder):
    require(not (folder/'pending.json').exists(),'存在未恢复的 Flash 测试，禁止覆盖备份索引。')
    require(shutil.disk_usage(folder).free>64*1024*1024,'D 盘空间不足')
    slot=stamp();p=folder/slot;p.mkdir()
    b=bytearray()
    for pos in range(0,N,1024*1024):
        chunk=dev.read_flash(pos,1024*1024)
        require(len(chunk)==1024*1024,'读取长度异常')
        b.extend(chunk)
        print('已读 %d / 16 MiB'%(len(b)//1048576),flush=True)
    require(len(b)==N and b[0]==0xe9 and b[12:14]==b'\x09\x00','备份不符合标准 ESP32-S3 启动头，未标记为有效备份。')
    file=p/'original_16MiB.bin'
    durable(file,b)
    digest=chip_digest(dev)
    require(digest==md(b) and sha(file.read_bytes())==sha(b),'设备或硬盘校验失败，停止。')
    note(p/'verified.json',{'id':ident,'sha256':sha(b),'device_md5':digest,'layout_matches':sha(b[0x8000:0x8c00])==EXPECTED['layout.ref']})
    temp=p/'index.tmp'
    note(temp,{'run':slot,'sha256':sha(b)})
    os.replace(temp,folder/'latest.json')
    print('Flash 备用分区匹配：',sha(b[0x8000:0x8c00])==EXPECTED['layout.ref'])
    print('BACKUP_OK',file,'\nSHA-256',sha(b))
    return p
def capture(esp,p,mode):
    serial=esp._port;serial.timeout=.25
    log=p/(stamp()+'-'+mode+'.log')
    print('串口日志',log,flush=True)
    start=time.monotonic(); marker='QY,SELLER_V7,'+mode+',GPIO46=LOW,PSRAM=8388608,UART=115200'
    boot=0;phases=peak=span=rearm=None;low=False;result='NO_RESULT'
    with log.open('x',encoding='utf8')as fp:
        while time.monotonic()-start<100:
            chunk=serial.readline()
            if not chunk:continue
            line=chunk.decode('utf8','replace').strip()
            fp.write(line+'\n');fp.flush()
            if 'QY,' in line or 'part=' in line or 'panic' in line.lower() or 'abort()' in line:print(line,flush=True)
            if marker in line:
                boot+=1
                if boot>1:result='REBOOT';break
            if 'QY,STOP' in line or 'GPIO46=ERROR' in line:result='GUARD_STOP';break
            if any(s in line.lower() for s in ['guru meditation','abort()','brownout detector','panic\'ed','assert failed']):
                result='FAULT';break
            m=re.search(r'QY,phases=(\d+),peak_refill_ticks=(\d+),phase_max_ticks=(\d+),observed_rearm_ticks=(\d+)',line)
            if m: phases,peak,span,rearm=map(int,m.groups())
            if 'QY,elapsed_ms=' in line and 'GPIO46=LOW' in line:low=True
            if 'QY,internal_test=' in line:
                ok='internal_test=OK,physical_timing=NOT_TESTED' in line
                if ok and boot==1 and low and phases==1024 and peak and span and rearm:
                    result='PASS_INTERNAL' if peak<=45120 else 'MARGIN_LOW'
                else:result='FAIL_OR_INCOMPLETE'
                break
        fp.write('HOST,'+result+'\n')
    print('主机判定',result,'。尚未验证真实屏幕电气时序。')
    if peak:print('峰值补数 %.2f us，最长整相位 %.2f ms，最大重装 %.2f us'%(peak/240,span/240000,rearm/240))
    return result
def write_ranges(dev,pairs):
    # Only two sector-aligned windows are permitted. No bootloader, partition
    # table, user NVS or second application. Disable automatic force/erase.
    handles=[]
    require(len(pairs)==2 and {(a,len(x)) for a,x in pairs}=={(APP,APP_SIZE),(OT,OT_SIZE)},'拒绝写入边界外内容。')
    for a,x in pairs:
        h=io.BytesIO(x);h.name='verified-%x.bin'%a;handles.append((a,h))
    opts=SimpleNamespace(addr_filename=handles,compress=True,no_compress=False,no_stub=False,
        force=False,erase_all=False,encrypt=False,encrypt_files=None,
        ignore_flash_encryption_efuse_setting=False,flash_size='keep',flash_freq='keep',flash_mode='keep',
        chip='esp32s3',no_progress=True)
    cmds.write_flash(dev,opts)
    for a,x in pairs:require(dev.read_flash(a,len(x))==x,'写回校验不符，保留 pending 恢复记录。')
def confirm(word):
    require(input('将写入 Flash。确认已核对设备并保持供电，输入 '+word+' 继续，其他输入退出：').strip()==word,'已取消。')
def do_flash(dev,ident,folder,p,original):
    marker=folder/'pending.json'
    require(not marker.exists(),'已有待恢复任务，先 restore。')
    layout=artifact('layout.ref')
    require(original[0x8000:0x8000+len(layout)]==layout and dev.read_flash(0x8000,len(layout))==layout,
        '分区表与专用测试包不同，拒绝固定地址写入。请用 RAM 方式。')
    require(compare(dev,original),'板上数据与上次备份不同，请重新备份。')
    buf=artifact('V7_FLASH.bin').ljust(APP_SIZE,b'\xff')
    word='FLASH-'+ident['mac'][-4:]
    confirm(word)
    note(marker,{'id':ident,'sha256':sha(original),'slot':p.name})
    write_ranges(dev,[(APP,buf),(OT,b'\xff'*OT_SIZE)])
    print('FLASH_TEST_WRITTEN，后续必须 restore。')
def restore(dev,ident,folder,p,original):
    marker=folder/'pending.json'
    require(marker.is_file(),'没有由本工具建立的待恢复记录，不做写入。RAM 测试只需断电。')
    job=data(marker)
    require(job=={'id':ident,'sha256':sha(original),'slot':p.name},'待恢复记录与备份不匹配，停止。')
    if not compare(dev,original):
        confirm('RESTORE-'+ident['mac'][-4:])
        write_ranges(dev,[(APP,original[APP:APP+APP_SIZE]),(OT,original[OT:OT+OT_SIZE])])
        require(compare(dev,original),'整片校验不同。停止，保留记录，不启动，不整片擦除。')
    os.replace(marker,p/(stamp()+'-restored.json'))
    print('RESTORE_OK，整片 MD5 与备份相同。保持下载状态，拔 USB 后再复装。')
def run(args):
    if args.action=='ports':listall();return
    if args.action not in ('restore','check','inspect','backup'):
        check_images()
    else:
        require(esptool.__version__=='4.12.0','请使用 esptool 4.12.0。')
    if args.action=='selftest':print('镜像与工具自检通过，未连接设备。');return
    require(args.port,'需显式给出在线串口')
    if args.action in ('ram','flash'):print('请确认丝印与 V7 示例一致，GPIO46 高有效；若不同请立即停止。')
    with openboard(args)as (rom,ident):
        folder=ARCHIVE/ident['mac']
        if args.action=='inspect':
            print('INSPECT_OK，仅识别，未备份或写 Flash。');return
        if args.action=='backup':
            folder.mkdir(exist_ok=True,parents=True)
            require(not (folder/'pending.json').exists(),'请先恢复旧测试。')
            backup(stub(rom,args),ident,folder);return
        p,original=latest(folder,ident)
        if args.action=='ram':
            require(not (folder/'pending.json').exists(),'请先恢复上次 Flash 测试。')
            print('仅加载至 RAM，保持 115200，不写 Flash。')
            # Use the ROM protocol directly. No running stub in the target RAM.
            cmds.load_ram(rom,SimpleNamespace(filename=io.BytesIO(artifact('V7_RAM.bin'))))
            result=capture(rom,p,'RAM')
            print('RAM 运行结束。断电即可退出。')
            require(result=='PASS_INTERNAL','没有取得满足门槛的结果。请保存日志，禁止据此接真屏。');return
        dev=stub(rom,args)
        if args.action=='check':
            require(compare(dev,original),'与备份不同。先排查 NVS / OTA 变化，未写 Flash。')
            print('CHECK_OK，芯片整片 MD5 与本机已验证备份一致。');return
        if args.action=='restore':restore(dev,ident,folder,p,original);return
        if args.action=='flash':
            do_flash(dev,ident,folder,p,original)
            dev._port.baudrate=115200
            dev.hard_reset()
            require(capture(dev,p,'FLASH')=='PASS_INTERNAL','测试不满足门槛。必须恢复。')
            print('请立即执行 restore，测试程序仍在 Flash。')
def main():
    if len(sys.argv)==1:
        print('卖家 V7 无屏联调  |  不执行持久刷机')
        print('先检查卖家 V7 型号，在完全断电后拆屏、电池、转接线和 TF 卡，再只接 USB 数据线。')
        listall()
        op=input('1 只读识别  2 备份  3 RAM 测试  4 只读比对  其他键退出\n请选择：').strip()
        if op not in ('1','2','3','4'):return 0
        sys.argv+=['inspect backup ram check'.split()[int(op)-1],input('输入实际端口（含 COM 前缀）：').strip()]
    parser=argparse.ArgumentParser()
    parser.add_argument('action',choices=['ports','selftest','inspect','backup','ram','check','flash','restore'])
    parser.add_argument('port',nargs='?')
    parser.add_argument('--manual',action='store_true',help='已经手动进入 ROM 下载模式')
    parser.add_argument('--baud',type=int,default=460800,choices=[115200,230400,460800])
    args=parser.parse_args()
    try:run(args)
    except (Exception,KeyboardInterrupt)as err:
        print('\nSTOP:',str(err)or '用户中止。')
        if args.action in ('flash','restore'):print('若已开始写入，保持屏幕断开。用同一块板和原始备份执行 restore。')
        return 1
    return 0
if __name__=='__main__':raise SystemExit(main())

