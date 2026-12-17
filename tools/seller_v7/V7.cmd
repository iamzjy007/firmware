@echo off
setlocal
chcp 65001 >nul
if not defined V7PY set "V7PY=D:\CodexTemp\v7-esptool-4.12\Scripts\python.exe"
if not exist "%V7PY%" set "V7PY=D:\program\Espressif\python_env\idf5.3_py3.11_env\Scripts\python.exe"
if not exist "%V7PY%" (
  echo Run setup.cmd with Python 3.11 first.
  exit /b 2
)
"%V7PY%" -I -B -X utf8 -u "%~dp0launch.py" %*
set "V7RC=%ERRORLEVEL%"
if "%~1"=="" pause
exit /b %V7RC%
