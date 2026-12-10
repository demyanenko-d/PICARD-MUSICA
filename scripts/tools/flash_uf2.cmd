@echo off
REM ==========================================================================
REM  flash_uf2.cmd <path-to-uf2>   --  load one UF2 onto the board
REM
REM  ASCII ONLY. cmd reads this file as CP866; UTF-8 Cyrillic here turns
REM  into garbage that breaks command parsing.
REM
REM  No USB CDC, so picotool cannot reboot the board into BOOTSEL: hold the button.
REM
REM  picotool returns -7 with no board; 'if errorlevel 1' is a signed >= test
REM  and passes it. Compare against 0.
REM ==========================================================================
setlocal

set "UF2=%~1"
if "%UF2%"=="" ( echo *** flash_uf2: no UF2 given *** & exit /b 1 )
if not exist "%UF2%" ( echo *** flash_uf2: not found: %UF2% *** & exit /b 1 )

REM picotool ships with the SDK install; take the newest version present.
set "PICOTOOL="
set "PT=%USERPROFILE%\.pico-sdk\picotool"
for /f "delims=" %%D in ('dir /b /o:n "%PT%" 2^>nul') do (
    if exist "%PT%\%%D\picotool\picotool.exe" set "PICOTOOL=%PT%\%%D\picotool\picotool.exe"
)
if not defined PICOTOOL ( echo *** flash_uf2: picotool.exe not found under %PT% *** & exit /b 1 )

REM Already in BOOTSEL? Then skip the prompt entirely.
"%PICOTOOL%" info >nul 2>&1
if "%ERRORLEVEL%"=="0" goto :load

echo.
echo     Hold BOOTSEL and plug the board in (or tap RESET while holding it).
echo     Waiting up to 60 seconds...
echo.
set /a TRIES=0
:wait
set /a TRIES+=1
if %TRIES% gtr 60 ( echo *** flash_uf2: no board in BOOTSEL mode after 60 s *** & exit /b 1 )
ping -n 2 127.0.0.1 >nul
"%PICOTOOL%" info >nul 2>&1
if not "%ERRORLEVEL%"=="0" goto :wait

:load
echo Loading %UF2% ...
REM -x runs the firmware right after loading, so the board comes up without
REM a manual power cycle.
"%PICOTOOL%" load -x "%UF2%"
if not "%ERRORLEVEL%"=="0" ( echo. & echo *** flash_uf2: load FAILED *** & exit /b 1 )

echo.
echo === FLASHED: %UF2% ===
exit /b 0
