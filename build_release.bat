@echo off
rem ===================================================================
rem  Modbus Fast Poll - one click build and package
rem  Double click this file to run the full pipeline:
rem    clean -> compile -> windeployqt -> green zip
rem
rem  This file is intentionally pure ASCII. cmd.exe reads .bat in the
rem  system ANSI codepage (GBK on a Chinese Windows), so any non-ASCII
rem  character here would be mangled.
rem
rem  Optional switches, pass after the file name in a console:
rem    build_release.bat -d         full package (includes vc_redist
rem                                and opengl32sw).
rem                                Default (no -d) is the SLIM package
rem                                without those.
rem    build_release.bat -Fast     incremental, skip clean
rem    build_release.bat -Test     run ctest after compile
rem    build_release.bat -Verify   verify the packaged folder
rem ===================================================================

setlocal
chcp 65001 >nul 2>&1

title Modbus Fast Poll build and package

rem --- repo root = parent of this script's folder ---
set "REPO=%~dp0"
if "%REPO:~-1%"=="\" set "REPO=%REPO:~0,-1%"

set "PS1=%REPO%\tools\build_release.ps1"

rem --- translate short switches to the PS1 parameter names ---
set "PSARGS="
set "MODE=Slim"
:parse
if "%~1"=="" goto :parsed
if /i "%~1"=="-d"      ( set "PSARGS=%PSARGS% -Full"   & set "MODE=Full" & shift & goto :parse )
if /i "%~1"=="-full"   ( set "PSARGS=%PSARGS% -Full"   & set "MODE=Full" & shift & goto :parse )
if /i "%~1"=="--full"  ( set "PSARGS=%PSARGS% -Full"   & set "MODE=Full" & shift & goto :parse )
if /i "%~1"=="-Fast"   ( set "PSARGS=%PSARGS% -Fast"   & shift & goto :parse )
if /i "%~1"=="-Test"   ( set "PSARGS=%PSARGS% -Test"   & shift & goto :parse )
if /i "%~1"=="-Verify" ( set "PSARGS=%PSARGS% -Verify" & shift & goto :parse )
rem unknown switch: pass through unchanged
set "PSARGS=%PSARGS% %~1"
shift
goto :parse
:parsed

echo ============================================================
echo   Modbus Fast Poll  -  build and package
echo ============================================================
echo   repo : %REPO%
echo   mode : %MODE% package
echo.

if not exist "%PS1%" (
    echo [ERROR] script not found:
    echo         %PS1%
    echo.
    goto :fail
)

rem --- make sure no running instance holds the exe ---
set "TASKLIST=%SystemRoot%\System32\tasklist.exe"
set "FINDEXE=%SystemRoot%\System32\find.exe"
"%TASKLIST%" /FI "IMAGENAME eq modbus_fast_poll.exe" /NH 2>nul | "%FINDEXE%" /I "modbus_fast_poll.exe" >nul
if not errorlevel 1 (
    echo [ERROR] modbus_fast_poll.exe is running.
    echo         Close the program first, otherwise linking fails
    echo         with LNK1104 cannot open modbus_fast_poll.exe.
    goto :fail
)

echo ------------------------------------------------------------
echo   running tools\build_release.ps1 %*
echo ------------------------------------------------------------
echo.

powershell -NoProfile -ExecutionPolicy Bypass -File "%PS1%" %PSARGS%
set "RC=%ERRORLEVEL%"

echo.
if not "%RC%"=="0" (
    echo ============================================================
    echo   FAILED  exit code %RC%
    echo ============================================================
    echo   Scroll up for the first error.
    goto :fail
)

echo ============================================================
echo   SUCCESS
echo ============================================================
echo   Output folder : %REPO%\..\work\modbus_fast_poll\release
echo   Zip           : %REPO%\..\work\modbus_fast_poll  (%MODE%)
echo.
goto :done

:fail
echo.
echo Press any key to close this window . . .
pause >nul
endlocal
exit /b 1

:done
echo Press any key to close this window . . .
pause >nul
endlocal
exit /b 0
