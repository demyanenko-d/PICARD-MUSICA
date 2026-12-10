@echo off
setlocal
REM ===========================================================================
REM  Release build: everything shipped to the user ends up in release\
REM
REM  ASCII ONLY. cmd reads this file as CP866; UTF-8 Cyrillic here turns
REM  into garbage that breaks command parsing.
REM
REM  Artefacts:
REM    1. ugly.$c                  TR-DOS application (Hobeta, for a real machine)
REM    2. ugly.sna                 the same app as a 128K snapshot, for emulators
REM    3. UMPLAYER.WMF               Wild Commander plugin for TS-Config
REM    4. soundsinth.uf2             firmware, one image for every machine
REM    5. example/set_config_*.txt   ready-made settings files
REM    6. bank.uf2                   instrument bank for flash, on its own
REM    7. GeneralUser-GS.LICENSE.txt licence of the SoundFont in that bank
REM    8. SGM.ssb                    bigger bank for the SD card, does not fit flash
REM    9. Timbres-of-Heaven.ssb      the widest one, also for the card
REM   10. SGM and Timbres licences   beside their banks
REM   11. build\sd.img               SD card image from SD\
REM
REM  Firmware and bank are separate images: a firmware update writes only
REM  its own blocks and leaves the bank in place.
REM
REM  The firmware is one image for every machine: the Z-Controller emulator
REM  is a setting on the card. Every build directory lives under build\.
REM ===========================================================================

cd /d "%~dp0.."
set RELEASE=%~dp0..\release
set BANKS=%RELEASE%\banks
set PICARD=%RELEASE%\picard

echo.
echo === [1/8] release directory ===
if not exist "%RELEASE%" mkdir "%RELEASE%"
if not exist "%BANKS%" mkdir "%BANKS%"
if not exist "%PICARD%" mkdir "%PICARD%"
if exist "%PICARD%\*.uf2" del /q "%PICARD%\*.uf2"

echo.
echo === [2/8] TR-DOS application ===
call "%~dp0build_trdos.bat" || goto :fail

echo.
echo === [3/8] Wild Commander plugin ===
call "%~dp0build_plugin.bat" || goto :fail

echo.
echo === [4/8] firmware ===
cmake -S . -B build\rp2350 -G Ninja >nul || goto :fail
cmake --build build\rp2350 -j 8 || goto :fail
copy /y "build\rp2350\soundsinth_firmware.uf2" "%PICARD%\soundsinth.uf2" >nul || goto :fail

echo.
echo === [5/8] example settings files ===
REM  Written by the same code the board writes them with, so they cannot
REM  drift from the firmware.
if not exist "%RELEASE%\example" mkdir "%RELEASE%\example"
for %%P in (tsconfig trdos divmmc) do (
    "build\pc\tools\Release\config_example.exe" %%P "%RELEASE%\example\set_config_%%P.txt" || goto :fail
)
echo.
echo === [6/8] bank image ===
REM  The bank is its own .uf2 at 1 MB: a firmware .uf2 never reaches there.
REM  picotool pads the last block to 256 bytes; the bootrom drops a shorter
REM  block silently and the board does not reboot. uf2_check.js verifies it.
if not exist "%BANKS%\GeneralUser-GS.ssb" (
    echo    no banks\GeneralUser-GS.ssb -- release ships WITHOUT the bank image, .mid will not play
    goto :banks_done
)

set "PICOTOOL="
set "PD=%USERPROFILE%\.pico-sdk\picotool"
for /f "delims=" %%D in ('dir /b /o:n "%PD%" 2^>nul') do (
    if exist "%PD%\%%D\picotool\picotool.exe" set "PICOTOOL=%PD%\%%D\picotool\picotool.exe"
)
if not defined PICOTOOL ( echo *** picotool.exe not found under %PD% & goto :fail )

REM  0x10100000 = XIP base + SOUNDSINTH_BANK_FLASH_OFFSET (1 MB).
"%PICOTOOL%" uf2 convert "%BANKS%\GeneralUser-GS.ssb" -t bin "%PICARD%\bank.uf2" -o 0x10100000 --family rp2350-arm-s || goto :fail
REM  convert does not add the RP2350-E10 absolute block: copy it from the firmware.
node "%~dp0tools\uf2_abs_block.js" "%PICARD%\bank.uf2" "%~dp0..\build\rp2350\soundsinth_firmware.uf2" || goto :fail
node "%~dp0tools\uf2_check.js" "%PICARD%\bank.uf2" || goto :fail
:banks_done

node "%~dp0tools\uf2_check.js" "%PICARD%\soundsinth.uf2" || goto :fail

REM  [7/8] Licences for the banks that are present.
REM
REM  The banks themselves are baked straight into release\banks\ by
REM  scripts\tools\bake_banks.js; this step only puts the licences beside them.
REM  SGM and Timbres do not fit the 16 MB flash: the board reads them from
REM  the SD card (SOUNDSINTH_BANK_SD_PATH); the flashed GeneralUser is the fallback.
echo.
echo === [7/8] bank licences ===
for %%B in (GeneralUser-GS SGM Timbres-of-Heaven) do (
    if exist "%BANKS%\%%B.ssb" (
        copy /y "%~dp0..\SF2\%%B.LICENSE.txt" "%BANKS%\%%B.LICENSE.txt" >nul || goto :fail
    ) else (
        echo    no banks\%%B.ssb -- bake it: node scripts\tools\bake_banks.js
    )
)

REM  [8/8] SD card image from SD\ -- it already has the fresh plugin in WC\.
echo.
echo === [8/8] SD card image ===
call "%~dp0build_sd.bat" || goto :fail
echo.
echo === DONE: release\ ===
for %%F in ("%RELEASE%\*") do echo    %%~nxF  %%~zF bytes
for %%F in ("%PICARD%\*") do echo    picard\%%~nxF  %%~zF bytes
for %%F in ("%BANKS%\*") do echo    banks\%%~nxF  %%~zF bytes
endlocal
exit /b 0

:fail
echo.
echo *** BUILD FAILED, code %errorlevel% ***
endlocal
exit /b 1
