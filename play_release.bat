@echo off
rem play_release.bat - boot release\leptos-<version>.iso in QEMU.
rem
rem Looks for qemu-system-x86_64 in this order:
rem   1. %QEMU% (full path to qemu-system-x86_64.exe)
rem   2. PATH
rem   3. %ProgramFiles%\qemu
rem   4. inside WSL
rem Install on Windows with: winget install SoftwareFreedomConservancy.QEMU
rem Serial output (kernel log) appears in this console window.

setlocal enabledelayedexpansion
cd /d "%~dp0"

rem The version is the one LeptOS itself says (VERSION_ID="2027.1").
set "VERSION="
for /f "tokens=2 delims==" %%V in ('findstr /b "VERSION_ID=" src\drive\etc\os-release') do set "VERSION=%%~V"
if not defined VERSION (
    echo ERROR: no VERSION_ID in src\drive\etc\os-release.
    exit /b 1
)
set "ISO=release\leptos-%VERSION%.iso"
set "QEMU_ARGS=-m 2048M -serial stdio -no-reboot -no-shutdown"

if not exist "%ISO%" (
    echo ERROR: %ISO% not found. Run pack_release.bat first.
    exit /b 1
)

if defined QEMU if exist "%QEMU%" goto run_windows

set "QEMU="
for /f "delims=" %%Q in ('where qemu-system-x86_64.exe 2^>nul') do (
    if not defined QEMU set "QEMU=%%Q"
)
if defined QEMU goto run_windows

if exist "%ProgramFiles%\qemu\qemu-system-x86_64.exe" (
    set "QEMU=%ProgramFiles%\qemu\qemu-system-x86_64.exe"
    goto run_windows
)

set "WSL=wsl"
if defined RATK_WSL_DISTRO set "WSL=wsl -d %RATK_WSL_DISTRO%"
where wsl >nul 2>nul
if not errorlevel 1 (
    %WSL% sh -c "command -v qemu-system-x86_64" >nul 2>nul
    rem wsl.exe's own errors are negative: "if not errorlevel 1" would take them for success.
    if "!errorlevel!"=="0" goto run_wsl
)

echo ERROR: QEMU not found.
echo Install it with:  winget install SoftwareFreedomConservancy.QEMU
echo or in WSL with:   sudo apt install qemu-system-x86
exit /b 1

:run_windows
echo === Booting %ISO% with "%QEMU%" ===
"%QEMU%" -cdrom "%ISO%" %QEMU_ARGS%
exit /b %errorlevel%

:run_wsl
echo === Booting %ISO% with QEMU in WSL ===
%WSL% --cd "%~dp0." qemu-system-x86_64 -cdrom "release/leptos-%VERSION%.iso" %QEMU_ARGS%
exit /b %errorlevel%
