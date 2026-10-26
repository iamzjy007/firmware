#!/usr/bin/env python3
from __future__ import annotations

import argparse
import json
import re
import threading
import time
import urllib.error
import urllib.request
from pathlib import Path

import serial

from epb_tool import build_txt, verify
from test_epb_integration import materialize

URL_OPENER = urllib.request.build_opener(urllib.request.ProxyHandler({}))


def request(url: str, token: str = '', data: bytes | None = None, content_type: str = '') -> bytes:
    headers = {}
    if token:
        headers['X-Device-Token'] = token
    if content_type:
        headers['Content-Type'] = content_type
    with URL_OPENER.open(urllib.request.Request(url, data=data, headers=headers), timeout=5) as response:
        return response.read()


def wait_http(ip: str, seconds: int = 20) -> None:
    for _ in range(seconds):
        time.sleep(1)
        try:
            status = json.loads(request(f'http://{ip}/api/status'))
            if status.get('ok') and status.get('wifi'):
                return
        except (OSError, urllib.error.URLError, json.JSONDecodeError):
            pass
    raise RuntimeError('device Wi-Fi did not become ready')


def multipart(name: str, content: bytes) -> tuple[bytes, str]:
    boundary = '----epb-hardware-validation'
    body = (
        f'--{boundary}\r\nContent-Disposition: form-data; name="file"; filename="{name}"\r\n'
        'Content-Type: application/octet-stream\r\n\r\n'
    ).encode() + content + f'\r\n--{boundary}--\r\n'.encode()
    return body, f'multipart/form-data; boundary={boundary}'


class SerialCapture:
    def __init__(self, port: str):
        self.serial = serial.Serial(port, 115200, timeout=0.1)
        self.parts: list[bytes] = []
        self.running = True
        self.thread = threading.Thread(target=self._read, daemon=True)
        self.thread.start()

    def _read(self) -> None:
        while self.running:
            data = self.serial.read(4096)
            if data:
                self.parts.append(data)

    def reset(self) -> None:
        self.serial.dtr = False
        self.serial.rts = True
        time.sleep(0.2)
        self.serial.rts = False

    def key(self, value: bytes, delay: float = 0.8) -> None:
        self.serial.write(value)
        time.sleep(delay)

    def text(self) -> str:
        return b''.join(self.parts).decode('utf-8', 'replace')

    def close(self) -> bytes:
        self.running = False
        self.thread.join(timeout=1)
        self.serial.close()
        return b''.join(self.parts)


def enter_provisioning(capture: SerialCapture) -> None:
    capture.reset()
    time.sleep(7)
    capture.key(b'S', 0.7)
    for _ in range(5):
        capture.key(b'd', 0.35)
    capture.key(b's', 0.5)


def sample_package() -> tuple[bytes, int]:
    chinese = '用于验证中文显示、英文 ESP32-S3 display、数字 12345、前后翻页和布局重排。'
    validation_id = time.time_ns()
    lines = []
    for chapter in range(1, 4):
        lines.append(f'Chapter {chapter} EPB hardware test {validation_id if chapter == 1 else ""}'.rstrip())
        lines.extend(f'P{chapter}-{paragraph:03d}: {chinese}' for paragraph in range(1, 81))
    package = build_txt(('\n'.join(lines) + '\n').encode(), 'EPB hardware validation')
    rendered, offsets = materialize(verify(package))
    assert rendered and len(offsets) == 3
    return package, offsets[1]


def validate_log(text: str, second_chapter_offset: int) -> dict:
    if 'validated RAW package chapters=3 paragraphs=243' not in text:
        raise AssertionError('EPB validation/open log missing')
    if 'opened epb-auto-test.epb' not in text or 'epb open ' not in text:
        raise AssertionError('EPB UI open log missing')
    pages = [tuple(int(value, 16 if field == 2 else 10) for field, value in enumerate(match))
             for match in re.findall(r'page start=(\d+) next=(\d+) layout=([0-9a-f]+) font=(\d+)', text)]
    if len(pages) < 6:
        raise AssertionError(f'not enough rendered pages: {len(pages)}')
    first, forward_one, forward_two, backward, reflow, chapter_jump = pages[-6:]
    if first[0] != 0:
        raise AssertionError(f'new EPB package restored stale offset {first[0]}')
    if not (first[1] == forward_one[0] and forward_one[1] == forward_two[0]):
        raise AssertionError('forward page boundaries are not contiguous')
    if backward[0] != forward_one[0]:
        raise AssertionError('backward page did not return to the previous start')
    if reflow[0] != backward[0] or reflow[2] == backward[2] or reflow[3] <= backward[3]:
        raise AssertionError('layout change did not preserve anchor and change layout identity')
    if chapter_jump[0] != second_chapter_offset:
        raise AssertionError(f'chapter jump offset {chapter_jump[0]} != {second_chapter_offset}')
    return {
        'open': True,
        'display': True,
        'forward_backward': True,
        'layout_reflow': True,
        'chapter_jump': True,
        'page_samples': pages[-6:],
    }


def main() -> None:
    parser = argparse.ArgumentParser(description='Automated EPB hardware validation')
    parser.add_argument('--port', default='COM3')
    parser.add_argument('--ip', default='192.168.1.99')
    parser.add_argument('--token', required=True)
    parser.add_argument('--log', type=Path, default=Path('build/epb-hardware-validation.log'))
    args = parser.parse_args()
    package, second_chapter_offset = sample_package()

    uploaded = False
    for _ in range(3):
        capture = SerialCapture(args.port)
        try:
            enter_provisioning(capture)
            wait_http(args.ip)
            body, content_type = multipart('epb-auto-test.epb', package)
            result = json.loads(request(
                f'http://{args.ip}/api/upload', args.token, body, content_type
            ))
            uploaded = bool(result.get('ok'))
        except RuntimeError:
            uploaded = False
        finally:
            capture.close()
        if uploaded:
            break
    if not uploaded:
        raise RuntimeError('EPB upload failed after retries')

    capture = SerialCapture(args.port)
    capture.reset()
    time.sleep(8)
    match = re.search(r'book\[(\d+)\] epb-auto-test\.epb', capture.text())
    if not match:
        capture.close()
        raise RuntimeError('uploaded EPB is absent from the book list')
    for _ in range(int(match.group(1))):
        capture.key(b'd', 0.7)
    capture.key(b's', 12)
    for key in (b'd', b'd', b'u'):
        capture.key(key, 1.8)
    capture.key(b'U', 2.2)
    capture.key(b's', 1.5)
    capture.key(b's', 1.5)
    capture.key(b'd', 1.0)
    capture.key(b's', 2.5)
    data = capture.close()
    args.log.parent.mkdir(parents=True, exist_ok=True)
    args.log.write_bytes(data)
    report = validate_log(data.decode('utf-8', 'replace'), second_chapter_offset)
    print(json.dumps(report, ensure_ascii=False, indent=2))


if __name__ == '__main__':
    main()
