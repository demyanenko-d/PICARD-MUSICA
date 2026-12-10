@echo off
REM ==========================================================================
REM  flash_bank.cmd [path-to-ssb]  --  flash the .ssb instrument bank over SWD
REM
REM  ASCII ONLY. cmd reads this file as CP866; UTF-8 Cyrillic here turns into
REM  garbage that breaks command parsing.
REM
REM  The bank is a separate flash region at 1 MB (SOUNDSINTH_BANK_FLASH_OFFSET).
REM  Firmware flashing writes only ELF sections below 1 MB and leaves it alone.
REM  Run once after baking a new bank: 15 MB over SWD takes minutes.
REM ==========================================================================
setlocal

set "SSB=%~1"
if "%SSB%"=="" set "SSB=%~dp0..\release\banks\GeneralUser-GS.ssb"
if not exist "%SSB%" (
    echo *** flash_bank: not found: %SSB%
    echo     Bake one first:
    echo       node scripts\tools\bake_banks.js gu
    exit /b 1
)

REM 0x10100000 = XIP base 0x10000000 + SOUNDSINTH_BANK_FLASH_OFFSET 0x100000.
set "ADDR=0x10100000"

set "OOCD="
set "OD=%USERPROFILE%\.pico-sdk\openocd"
for /f "delims=" %%D in ('dir /b /o:n "%OD%" 2^>nul') do (
    if exist "%OD%\%%D\openocd.exe" set "OOCD=%OD%\%%D"
)
if not defined OOCD ( echo *** flash_bank: openocd.exe not found under %OD% & exit /b 1 )

for %%F in ("%SSB%") do echo Flashing bank %%~nxF (%%~zF bytes) at %ADDR% -- this takes minutes.

"%OOCD%\openocd.exe" -s "%OOCD%\scripts" ^
    -f interface/cmsis-dap.cfg ^
    -f target/rp2350.cfg ^
    -c "adapter speed 5000" ^
    -c "init" ^
    -c "reset init" ^
    -c "flash write_image erase \"%SSB:\=/%\" %ADDR% bin" ^
    -c "reset run" ^
    -c "shutdown"

if not "%ERRORLEVEL%"=="0" (
    echo.
    echo     Write failed. Our firmware reprograms QMI for PSRAM and OpenOCD
    echo     then cannot restore XIP -- same failure mode as flash_swd.cmd.
    echo     Doing a rescue reset and retrying once.
    echo.
    "%OOCD%\openocd.exe" -s "%OOCD%\scripts" ^
        -f interface/cmsis-dap.cfg ^
        -f target/rp2350-rescue.cfg ^
        -c "init" ^
        -c "shutdown"

    "%OOCD%\openocd.exe" -s "%OOCD%\scripts" ^
        -f interface/cmsis-dap.cfg ^
        -f target/rp2350.cfg ^
        -c "adapter speed 5000" ^
        -c "init" ^
        -c "reset init" ^
        -c "flash write_image erase \"%SSB:\=/%\" %ADDR% bin" ^
        -c "reset run" ^
        -c "shutdown"

    if not "%ERRORLEVEL%"=="0" (
        echo.
        echo *** flash_bank: FAILED ***
        exit /b 1
    )
)

echo.
echo === BANK FLASHED at %ADDR% ===
echo     The board prints "boot: bank ..." on the next start if it reads back.
exit /b 0
