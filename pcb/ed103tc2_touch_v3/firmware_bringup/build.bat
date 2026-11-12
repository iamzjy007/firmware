@echo off
setlocal
rem Run from an ESP-IDF 5.3+ shell. Never flashes automatically.
cd /d "%~dp0"
idf.py -DIDF_TARGET=esp32s3 build
exit /b %ERRORLEVEL%
