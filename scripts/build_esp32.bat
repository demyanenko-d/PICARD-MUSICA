@echo off
chcp 65001 >nul
REM ===========================================================================
REM build_esp32.bat - build the ESP32-C3 bridge firmware (esp32bridge)
REM
REM Needs ESP-IDF v6.1.1 installed by eim. Its place: IDF_PATH and
REM IDF_TOOLS_PATH, by default C:\esp\v6.1.1\esp-idf and C:\Espressif\tools.
REM Everything is written to build\esp32bridge. Extra arguments go to idf.py:
REM   scripts\build_esp32.bat                      build
REM   scripts\build_esp32.bat -p COM5 flash        build and flash
REM ===========================================================================

setlocal

if not defined IDF_PATH set "IDF_PATH=C:\esp\v6.1.1\esp-idf"
if not defined IDF_TOOLS_PATH set "IDF_TOOLS_PATH=C:\Espressif\tools"
if not defined IDF_PYTHON_ENV_PATH set "IDF_PYTHON_ENV_PATH=%IDF_TOOLS_PATH%\python\v6.1.1\venv"
if not exist "%IDF_PATH%\tools\idf.py" ( echo ERROR: no ESP-IDF in "%IDF_PATH%" & exit /b 1 )

REM Started from Git Bash idf.py refuses to work
set PYTHONUTF8=1
set MSYSTEM=
set PYTHONDONTWRITEBYTECODE=1
set IDF_CCACHE_ENABLE=0
set IDF_COMPONENT_MANAGER=0
set "PATH=%IDF_PYTHON_ENV_PATH%\Scripts;%PATH%"
for /d %%D in ("%IDF_TOOLS_PATH%\cmake\*") do set "PATH=%%D\bin;%PATH%"
for /d %%D in ("%IDF_TOOLS_PATH%\ninja\*") do set "PATH=%%D;%PATH%"
for /d %%D in ("%IDF_TOOLS_PATH%\riscv32-esp-elf\*") do set "PATH=%%D\riscv32-esp-elf\bin;%PATH%"
for /d %%D in ("%IDF_TOOLS_PATH%\esp-rom-elfs\*") do set "ESP_ROM_ELF_DIR=%%D\"

set "ARGS=%*"
if not defined ARGS set ARGS=build
set "OUT=%~dp0..\build\esp32bridge"
if not exist "%OUT%" mkdir "%OUT%"
cd /d "%~dp0..\esp32bridge"

python "%IDF_PATH%\tools\idf.py" -B "%OUT%" -DSDKCONFIG="%OUT%\sdkconfig" %ARGS%
exit /b %errorlevel%
