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

"%PY%" "%IDF_PATH%\tools\idf.py" fullclean
"%PY%" "%IDF_PATH%\tools\idf.py" set-target esp32s3
"%PY%" "%IDF_PATH%\tools\idf.py" build
if errorlevel 1 exit /b 1
"%PY%" "%IDF_PATH%\tools\idf.py" -p COM3 flash
exit /b %ERRORLEVEL%
