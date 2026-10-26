@echo off
setlocal
set "IDF_PATH=D:\program\Espressif\frameworks\esp-idf-v5.3.5"
set "IDF_TOOLS_PATH=D:\program\Espressif"
set "IDF_PYTHON_ENV_PATH=D:\program\Espressif\python_env\idf5.3_py3.11_env"
set "PATH=D:\program\Espressif\tools\idf-python\3.11.2;D:\program\Espressif\python_env\idf5.3_py3.11_env\Scripts;%PATH%"

call "%IDF_PATH%\export.bat"
if errorlevel 1 exit /b 1

cd /d "%~dp0"

echo === Python ===
where python
"%IDF_PYTHON_ENV_PATH%\Scripts\python.exe" -c "import sys,click; print(sys.executable); print('click', click.__version__)"
if errorlevel 1 exit /b 1

if not exist sdkconfig (
    echo === first configure: set-target esp32s3 ===
    "%IDF_PYTHON_ENV_PATH%\Scripts\python.exe" "%IDF_PATH%\tools\idf.py" set-target esp32s3
    if errorlevel 1 exit /b 1
) else (
    echo === reuse existing sdkconfig; use rebuild_flash.bat for fullclean ===
)

echo === build ===
"%IDF_PYTHON_ENV_PATH%\Scripts\python.exe" "%IDF_PATH%\tools\idf.py" build
exit /b %ERRORLEVEL%
