@echo off
setlocal
set "IDF_PATH=D:\program\Espressif\frameworks\esp-idf-v5.3.5"
set "IDF_TOOLS_PATH=D:\program\Espressif"
set "IDF_PYTHON_ENV_PATH=D:\program\Espressif\python_env\idf5.3_py3.11_env"
set "PATH=D:\program\Espressif\tools\idf-python\3.11.2;D:\program\Espressif\python_env\idf5.3_py3.11_env\Scripts;%PATH%"
set "PY=%IDF_PYTHON_ENV_PATH%\Scripts\python.exe"

call "%IDF_PATH%\export.bat"
if errorlevel 1 exit /b 1

cd /d "%~dp0"

if "%~1"=="" (
  echo Usage: %~nx0 build ^| flash [COMx] ^| monitor [COMx] ^| flashmon [COMx]
  exit /b 1
)

if /i "%~1"=="build" (
  "%PY%" "%IDF_PATH%\tools\idf.py" build
  exit /b %ERRORLEVEL%
)

set "PORT=%~2"
if "%PORT%"=="" set "PORT=COM3"

if /i "%~1"=="flash" (
  "%PY%" "%IDF_PATH%\tools\idf.py" -p %PORT% flash
  exit /b %ERRORLEVEL%
)

if /i "%~1"=="monitor" (
  set PYTHONIOENCODING=utf-8
  set PYTHONUTF8=1
  "%PY%" "%IDF_PATH%\tools\idf.py" -p %PORT% monitor
  exit /b %ERRORLEVEL%
)

if /i "%~1"=="flashmon" (
  set PYTHONIOENCODING=utf-8
  set PYTHONUTF8=1
  "%PY%" "%IDF_PATH%\tools\idf.py" -p %PORT% flash monitor
  exit /b %ERRORLEVEL%
)

echo Unknown command: %~1
exit /b 1
