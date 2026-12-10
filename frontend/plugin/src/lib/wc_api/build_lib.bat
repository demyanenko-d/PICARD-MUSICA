@echo off
REM ===========================================================================
REM build_lib.bat - build the static library wc_api.lib
REM
REM Every WC API function is a separate .rel module: the SDCC linker pulls
REM from a .lib only the modules with the symbols it needs.
REM ===========================================================================

setlocal

cd /d "%~dp0"

set ASFLAGS=-plosff
set BUILDDIR=..\..\..\obj\wc_api
set LIBFILE=..\..\..\obj\wc_api.lib

REM --- Directory for .rel files ---
if not exist "%BUILDDIR%" mkdir "%BUILDDIR%"

REM --- Assemble every .s -> .rel ---
for %%f in (*.s) do (
    sdasz80 %ASFLAGS% "%BUILDDIR%\%%~nf.rel" "%%f" >nul
    if errorlevel 1 ( echo FAIL %%f && exit /b 1 )
)

REM --- Delete the old library ---
if exist "%LIBFILE%" del "%LIBFILE%"

REM --- Create the .lib archive (cmd does not expand *.rel for sdar) ---
setlocal enabledelayedexpansion
set RELFILES=
for %%f in ("%BUILDDIR%\*.rel") do set RELFILES=!RELFILES! "%%f"
sdar -rc "%LIBFILE%" %RELFILES% >nul
if errorlevel 1 ( echo FAIL sdar && exit /b 1 )
endlocal

echo   wc_api.lib OK
exit /b 0
