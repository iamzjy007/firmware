@echo off
setlocal
if not exist D:\ (exit /b 2)
set "V=D:\CodexTemp\v7-esptool-4.12"
set "TEMP=D:\CodexTemp\V7-install-%RANDOM%-%RANDOM%"
mkdir "%TEMP%" || exit /b 1
set "TMP=%TEMP%"
set "TMPDIR=%TEMP%"
set "PYTHONDONTWRITEBYTECODE=1"
if not exist "%V%\Scripts\python.exe" (
 py -3.11 -m venv "%V%" || exit /b 1
)
"%V%\Scripts\python.exe" -m pip install --no-cache-dir esptool==4.12.0 pyserial==3.5 || exit /b 1
rmdir "%TEMP%" 2>nul
set "V7PY=%V%\Scripts\python.exe"
call "%~dp0V7.cmd" selftest
