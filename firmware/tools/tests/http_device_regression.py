#!/usr/bin/env python3
"""Opt-in real-device HTTP regression. Creates and deletes one uniquely named test book.
Usage: DEVICE_TOKEN=... python http_device_regression.py --device http://192.168.1.20
Token values are never printed. Does not perform OTA or change radio preferences.
"""
import argparse
import http.client
import json
import os
import socket
import time
import uuid
from urllib.parse import urlsplit


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('--device', required=True)
    args = parser.parse_args()
    token = os.environ.get('DEVICE_TOKEN', '')
    if len(token) != 32:
        parser.error('set DEVICE_TOKEN securely in the process environment')
    url = urlsplit(args.device)
    if url.scheme != 'http' or not url.hostname:
        parser.error('--device must be a device HTTP origin')
    host, port = url.hostname, url.port or 80
    name = 'http-regression-' + uuid.uuid4().hex[:12] + '.txt'

    def request(method, path, data=None, content_type=None):
        connection = http.client.HTTPConnection(host, port, timeout=3)
        headers = {'X-Device-Token': token, 'Connection': 'close'}
        if content_type:
            headers['Content-Type'] = content_type
        try:
            connection.request(method, path, body=data, headers=headers)
            response = connection.getresponse()
            return response.status, response.read()
        finally:
            connection.close()

    boundary = 'HttpRegressionBoundary'
    preamble = (f'--{boundary}\r\nContent-Disposition: form-data; name="file"; filename="{name}"\r\n'
                'Content-Type: text/plain\r\n\r\n').encode()
    suffix = f'\r\n--{boundary}--\r\n'.encode()
    original = b'original'
    status, body = request('POST', '/api/upload', preamble + original + suffix,
                           'multipart/form-data; boundary=' + boundary)
    assert status == 200 and json.loads(body)['ok'], (status, body)
    stalled = None
    try:
        stalled = socket.create_connection((host, port), timeout=3)
        partial = preamble + b'x' * 1200
        headers = (f'POST /api/upload HTTP/1.1\r\nHost: {host}\r\nX-Device-Token: {token}\r\n'
                   f'Content-Type: multipart/form-data; boundary={boundary}\r\n'
                   'Content-Length: 300000\r\nConnection: close\r\n\r\n').encode()
        stalled.sendall(headers + partial)
        time.sleep(0.5)
        before = time.monotonic()
        status, body = request('GET', '/api/status')
        assert status == 200 and json.loads(body)['ok']
        assert time.monotonic() - before < 2.5, 'status blocked behind stalled upload'
        status, _ = request('POST', '/api/upload', preamble + b'other' + suffix,
                            'multipart/form-data; boundary=' + boundary)
        assert status == 503, f'expected single-transfer rejection, got {status}'
        stalled.close()
        stalled = None
        # Give the aborted receive worker time to abort its transaction.
        deadline = time.monotonic() + 4
        while True:
            status, body = request('POST', '/api/delete', b'{"names":[]}', 'application/json')
            if status == 200:
                break
            assert status == 503 and time.monotonic() < deadline, 'aborted worker did not release transfer slot'
            time.sleep(0.1)
        status, body = request('GET', '/api/books')
        books = json.loads(body)['books']
        entry = next(book for book in books if book['name'] == name)
        assert entry['size'] == len(original), 'incomplete overwrite replaced committed book'
        print('PASS: responsive status, single-transfer limit, disconnect cleanup, committed file preservation')
    finally:
        if stalled is not None:
            stalled.close()
        # Best effort cleanup after the slot is released; do not hide assertion failures.
        time.sleep(0.2)
        try:
            request('POST', '/api/delete', json.dumps({'names': [name]}).encode(), 'application/json')
        except OSError:
            print('Cleanup deferred: remove the uniquely named http-regression test book on the device.')


if __name__ == '__main__':
    main()
