@echo off
rem install_deps.bat - install everything the build needs on the build machine
rem
rem   install_deps.bat           install what is missing, then check
rem   install_deps.bat --check   only check, change nothing
rem
rem The build machine is one reached with ssh, or WSL: tools\on_build_machine.bat
rem says how to choose. It needs apt (Debian, Ubuntu). Runs install_deps.sh
rem there as root: over ssh, sudo asks for your password; WSL asks for none.

setlocal
cd /d "%~dp0"

echo === The build's dependencies ===
if "%~1"=="--check" (
    call tools\on_build_machine.bat "sh ./install_deps.sh --check"
) else (
    call tools\on_build_machine.bat --root "sh ./install_deps.sh"
)
if not "%errorlevel%"=="0" (
    echo.
    echo ERROR: not everything is installed; see above.
    exit /b 1
)

echo.
echo === Ready. Build with pack_release.bat ===
endlocal
exit /b 0
