"""RAM-only trace loader. Use after confirming ROM and matching the whole Flash."""
import argparse
import io
import sys
import time
from pathlib import Path
from types import SimpleNamespace

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / 'seller_v7'))
import probe as v


def validate(blob, digest):
    v.check_images()
    v.require(v.sha(blob) == digest.lower(), 'unexpected diagnostic SHA256')
    img = v.cmds.LoadFirmwareImage('ESP32-S3', io.BytesIO(blob))
    v.require(img.chip_id == 9 and img.checksum == img.calculate_checksum()
              and img.stored_digest == img.calc_digest and img.stored_digest,
              'invalid ESP32-S3 image')
    v.require(len(img.segments) == 3 and any(
        0x40370000 <= s.addr <= img.entrypoint < s.addr + len(s.data) <= 0x403e0000
        for s in img.segments), 'entry not in IRAM')
    for s in img.segments:
        v.require(any(lo <= s.addr < s.addr + len(s.data) <= hi for lo, hi in (
            (0x3fc88000, 0x3fcf0000), (0x40370000, 0x403e0000))), 'non-RAM segment')
    v.require(b'QY,diag=' in blob and b'QY,STOP,GPIO46' in blob, 'unexpected application')


def record(rom, folder):
    serial = rom._port
    serial.timeout = .25
    deadline = time.monotonic() + 100
    started = stopped = trace = False
    with (folder / (v.stamp() + '-DIAG.log')).open('x', encoding='utf8') as log:
        while time.monotonic() < deadline:
            line = serial.readline().decode('utf8', 'replace').strip()
            if not line:
                continue
            print(line, file=log, flush=True)
            if 'QY,' in line or 'part=' in line:
                print(line, flush=True)
            v.require(not any(x in line.lower() for x in (
                'qy,stop', 'gpio46=error', 'brownout detector', 'guru meditation',
                'abort()', "panic\'ed", 'assert failed')), 'guard or runtime fault')
            if 'QY,SELLER_V7,' in line:
                v.require(not started and 'RAM,GPIO46=LOW,PSRAM=8388608,UART=115200' in line, 'boot')
                started = True
            if 'QY,elapsed_ms=' in line:
                stopped = 'GPIO46=LOW' in line
            if 'QY,diagnostic_complete=' in line:
                trace = 'qualification=NOT_RUN' in line
            if 'QY,internal_test=' in line:
                v.require(started and stopped and trace and 'physical_timing=NOT_TESTED' in line,
                          'incomplete trace')
                print('TRACE_RECORDED, qualification=NOT_RUN')
                return 0 if 'internal_test=OK' in line else 1
    raise RuntimeError('no result')


def main():
    p = argparse.ArgumentParser()
    p.add_argument('image', type=Path)
    p.add_argument('digest')
    p.add_argument('--port')
    p.add_argument('--backup-sha256')
    args = p.parse_args()
    blob = args.image.read_bytes()
    validate(blob, args.digest)
    print('RAM_IMAGE_OK', v.sha(blob))
    if not args.port:
        return 0
    v.require(args.backup_sha256, 'require verified backup digest')
    with v.openboard(SimpleNamespace(port=args.port, manual=True)) as (rom, ident):
        folder = v.ARCHIVE / ident['mac']
        v.require(not (folder / 'pending.json').exists(), 'pending Flash operation')
        run, b = v.latest(folder, ident)
        v.require(v.sha(b) == args.backup_sha256.lower(), 'wrong backup')
        v.cmds.load_ram(rom, SimpleNamespace(filename=io.BytesIO(blob)))
        return record(rom, run)


if __name__ == '__main__':
    sys.exit(main())
