"""Compare the actual runtime image with the current production sources.

    python bookstore/tools/check_image_sources.py epdiy-bookstore:pilot-20261102

Runs a temporary read-only, network-disabled container with no deployment data or
credentials. Requires the explicitly local Docker daemon used by this project.
"""
import argparse
import hashlib
import json
import os
from pathlib import Path
import subprocess

REPOSITORY = Path(__file__).resolve().parents[2]
ROOTS = {
    'backend': REPOSITORY / 'bookstore' / 'backend',
    'deploy': REPOSITORY / 'bookstore' / 'deploy',
    'frontend': REPOSITORY / 'bookstore' / 'frontend' / 'dist',
    'epb-tools': REPOSITORY / 'firmware' / 'tools' / 'epb',
}
REMOTE = r'''
import hashlib,json
from pathlib import Path
result={}
for name,root in [('backend','/app/backend'),('deploy','/app/deploy'),('frontend','/app/frontend/dist'),('epb-tools','/app/epb-tools')]:
    for path in Path(root).rglob('*'):
        if not path.is_file() or '__pycache__' in path.parts: continue
        relative=path.relative_to(root).as_posix()
        if name=='backend' and path.suffix!='.py' and relative!='requirements.txt': continue
        if name=='deploy' and ('tests' in Path(relative).parts or path.suffix not in ['.py','.sh','.yml','.in']): continue
        if name=='epb-tools' and relative not in ['epb_tool.py','batch_convert.py']: continue
        result[name+'/'+relative]=hashlib.sha256(path.read_bytes()).hexdigest()
print(json.dumps(result,sort_keys=True))
'''


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument('image')
    args = parser.parse_args()
    expected = {}
    for name, root in ROOTS.items():
        if not root.is_dir():
            raise SystemExit(f'Missing source/build directory: {root}')
        for path in root.rglob('*'):
            if not path.is_file() or '__pycache__' in path.parts:
                continue
            relative = path.relative_to(root).as_posix()
            if name == 'backend' and path.suffix != '.py' and relative != 'requirements.txt':
                continue
            # The Docker build deliberately excludes deploy/tests. Those tests
            # run on the build host and are not production runtime sources.
            if name == 'deploy' and ('tests' in Path(relative).parts or path.suffix not in ['.py', '.sh', '.yml', '.in']):
                continue
            if name == 'epb-tools' and relative not in ['epb_tool.py', 'batch_convert.py']:
                continue
            expected[name + '/' + relative] = hashlib.sha256(path.read_bytes()).hexdigest()
    environment = dict(os.environ)
    for selector in ['DOCKER_HOST', 'DOCKER_CONTEXT', 'DOCKER_TLS', 'DOCKER_TLS_VERIFY', 'DOCKER_CERT_PATH']:
        environment.pop(selector, None)
    completed = subprocess.run([
        'docker', '--host=unix:///var/run/docker.sock', 'run', '--rm',
        '--network', 'none', '--read-only', '--cap-drop', 'ALL',
        '--security-opt', 'no-new-privileges:true', '--entrypoint', 'python',
        args.image, '-c', REMOTE,
    ], check=True, capture_output=True, text=True, env=environment, timeout=45)
    actual = json.loads(completed.stdout)
    differences = [key for key in sorted(set(expected) | set(actual)) if expected.get(key) != actual.get(key)]
    report = {'status': 'failed' if differences else 'passed', 'image': args.image, 'compared_files': len(expected), 'different_paths': differences, 'excluded_nonruntime_tests': ['deploy/tests/'], 'credentials_mounted': False}
    print(json.dumps(report, ensure_ascii=False, indent=2))
    if differences:
        raise SystemExit(1)


if __name__ == '__main__':
    main()
