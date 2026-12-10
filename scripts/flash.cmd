@echo off
REM ==========================================================================
REM  Build and flash the firmware.
REM
REM    flash.cmd            flash over SWD through the debug probe (default)
REM    flash.cmd bootsel    flash through the BOOTSEL button instead
REM
REM  ASCII ONLY: cmd reads this file as CP866.
REM
REM  SWD by default: no button, no re-plug.
REM
REM  Build directory build\rp2350 is the one build.bat uses.
REM ==========================================================================
setlocal
cd /d "%~dp0.."

echo.
echo === building firmware ===
cmake -S . -B build\rp2350 -G Ninja >nul || goto :fail
cmake --build build\rp2350 -j 8 || goto :fail

if /i "%~1"=="bootsel" (
    call "%~dp0tools\flash_uf2.cmd" "%~dp0..\build\rp2350\soundsinth_firmware.uf2" || goto :fail
) else (
    call "%~dp0tools\flash_swd.cmd" "%~dp0..\build\rp2350\soundsinth_firmware.elf" || goto :fail
)
endlocal
exit /b 0

:fail
echo.
echo *** FAILED, code %errorlevel% ***
endlocal
exit /b 1
