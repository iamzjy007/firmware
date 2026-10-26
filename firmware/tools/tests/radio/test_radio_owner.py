"""Compile production radio request/owner functions with deterministic RTOS/HTTP shims.

This is a scheduler and fault-injection test, not a hardware/BLE test. The
functions are extracted from sys_radio.c so their queue/result logic is tested
without maintaining a second implementation of the state machine.
"""
from pathlib import Path
import re
import subprocess
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[3]
SOURCE = ROOT / 'components/sys_status/sys_radio.c'


def function(source, name):
    mask = re.sub(r'"(?:\\.|[^"\\])*"|\'(?:\\.|[^\'\\])*\'|/\*.*?\*/|//[^\n]*',
                  lambda m: ' ' * len(m.group()), source, flags=re.S)
    match = re.search(r'^(?:static )?(?:bool|void) ' + name + r'\([^;]*?\)\s*\{', mask, re.M)
    if not match:
        raise AssertionError(f'missing production function {name}')
    brace = mask.index('{', match.start())
    level = 1
    end = brace + 1
    while level:
        level += (mask[end] == '{') - (mask[end] == '}')
        end += 1
    return source[match.start():end]


class RadioOwnerTests(unittest.TestCase):
    def test_queue_ids_cancel_timeout_and_http_failure(self):
        source = SOURCE.read_text()
        names = ['prov_stop', 'finish_request', 'sys_radio_request_result', 'submit_message',
                 'sys_radio_request', 'sys_radio_resume', 'run_radio', 'needs_http_stopped', 'radio_worker']
        fragments = '\n'.join(function(source, name) for name in names)
        harness = Path(__file__).with_name('radio_owner_harness.c').read_text()
        with tempfile.TemporaryDirectory() as directory:
            generated = Path(directory) / 'radio_owner.c'
            generated.write_text(harness.replace('/* PRODUCTION_FUNCTIONS */', fragments))
            binary = Path(directory) / 'radio_owner'
            subprocess.run(['cc', '-std=c11', '-Wall', '-Wextra', '-Werror', '-O1', '-g',
                            '-fsanitize=address,undefined', '-fno-omit-frame-pointer',
                            '-I', str(ROOT / 'components/sys_status/include'),
                            str(generated), '-o', str(binary)], check=True)
            result = subprocess.run([str(binary)], check=True, capture_output=True, text=True)
            self.assertIn('14 radio owner scenarios passed', result.stdout)


if __name__ == '__main__':
    unittest.main()
