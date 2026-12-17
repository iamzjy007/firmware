# Offline only. Requires esp-clang, lld-link on PATH and Python 3 x64.
$ErrorActionPreference = 'Stop'
$out = Join-Path ([IO.Path]::GetTempPath()) ('qy-sampler-' + [guid]::NewGuid())
New-Item -ItemType Directory -Path $out | Out-Null
& clang.exe --target=x86_64-pc-windows-msvc -O2 -ffreestanding -c "$PSScriptRoot/test_signals.c" -o "$out/test_signals.obj"
if ($LASTEXITCODE) { throw 'Compile failed' }
& lld-link.exe /dll /noentry /nodefaultlib "/out:$out/test_signals.dll" "$out/test_signals.obj"
if ($LASTEXITCODE) { throw 'Link failed' }
@'
import ctypes, sys
dll = ctypes.CDLL(sys.argv[1])
for fault, expected in [(0,0),(799,799),(800,800),(801,801),(802,802),(1404,1404),
                        (-1,801),(-2,-2),(-3,801),(0,0)]:
    result = dll.probe(fault)
    if result != expected:
        raise RuntimeError((fault, expected, result))
    print(f"probe({fault}) = {result}")
'@ | python -I -B - "$out/test_signals.dll"
if ($LASTEXITCODE) { throw 'Sampler regression failed' }
