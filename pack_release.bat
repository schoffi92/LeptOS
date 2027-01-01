@echo off
rem pack_release.bat - clean build of LeptOS, the ISO copied to release\ as
rem leptos-<version>.iso, with its SHA-256 beside it (leptos-<version>.iso.sha256,
rem which "sha256sum -c" reads).
rem
rem Builds on a Linux machine reached with ssh, or in WSL:
rem tools\on_build_machine.bat says how to choose.
rem It needs make, gcc, nasm, GRUB, xorriso and more: install_deps.bat.

setlocal
cd /d "%~dp0"

rem The version is the one LeptOS itself says (VERSION_ID="2027.1").
set "VERSION="
for /f "tokens=2 delims==" %%V in ('findstr /b "VERSION_ID=" src\drive\etc\os-release') do set "VERSION=%%~V"
if not defined VERSION (
    echo ERROR: no VERSION_ID in src\drive\etc\os-release.
    exit /b 1
)
set "OUT=leptos-%VERSION%.iso"

echo === Building LeptOS %VERSION% ===
call tools\on_build_machine.bat "export LC_ALL=C.UTF-8; make clean && make -j$(nproc) iso"
if not "%errorlevel%"=="0" (
    echo.
    echo ERROR: build failed.
    exit /b 1
)

if not exist "build\ratkernel.iso" (
    echo ERROR: build\ratkernel.iso was not produced.
    exit /b 1
)

if not exist "release" mkdir "release"
copy /y "build\ratkernel.iso" "release\%OUT%" >nul
if errorlevel 1 (
    echo ERROR: could not copy the ISO to release\. Is a virtual machine using it?
    exit /b 1
)
powershell -NoProfile -Command "$h = (Get-FileHash -Algorithm SHA256 'release\%OUT%').Hash.ToLower(); [IO.File]::WriteAllText('%CD%\release\%OUT%.sha256', $h + '  %OUT%' + [char]10); 'SHA-256: ' + $h"
if errorlevel 1 (
    echo ERROR: could not write release\%OUT%.sha256.
    exit /b 1
)

echo.
echo === Release packed: %CD%\release\%OUT% ===
endlocal
exit /b 0
