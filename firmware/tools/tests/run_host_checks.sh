#!/usr/bin/env bash
# Run from any directory. A failure retains the underlying runner's exit code.
set -euo pipefail
cd "$(dirname "$0")/../.."
python3 -m unittest discover -s tools/epb -p test_batch_convert.py -v
python3 -m unittest discover -s tools/epb -p test_epb_integration.py -v
python3 -m unittest discover -s tools/tests -p '*host*test.py' -v
python3 -m unittest discover -s tools/tests -p test_bookmark_host.py -v
python3 -m unittest discover -s tools/tests -p test_blufi_host.py -v
python3 -m unittest discover -s tools/tests/radio -p test_radio_owner.py -v
cd ../epdiy-blufi-uniapp
npm test
