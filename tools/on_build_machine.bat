@echo off
rem on_build_machine.bat - run a shell command in this repository on the Linux
rem machine that builds LeptOS. Returns the command's exit code.
rem
rem   call tools\on_build_machine.bat "make iso"
rem   call tools\on_build_machine.bat --root "./install_deps.sh"
rem
rem The machine is one reached with ssh (a virtual machine, say) if the file
rem build_host.bat is in the repository's folder. It is yours, not in git:
rem
rem   set "RATK_BUILD_HOST=leptos-build"
rem   set "RATK_BUILD_DIR=/mnt/f_work/2027/RatKernel"
rem
rem HOST is what ssh takes (user@address, or a name in %USERPROFILE%\.ssh\config),
rem DIR this same folder as that machine sees it (a shared folder). Under /mnt/
rem the build's own files stay on the machine's disk (see the Makefile).
rem
rem Without that file it is WSL: the default distro, or RATK_WSL_DISTRO.

setlocal
set "ROOT="
if "%~1"=="--root" (
    set "ROOT=1"
    shift
)
set "COMMAND=%~1"
if not defined COMMAND (
    echo usage: on_build_machine.bat [--root] "command"
    exit /b 2
)
if exist "%~dp0..\build_host.bat" call "%~dp0..\build_host.bat"
if defined RATK_BUILD_HOST goto ssh

set "WSL=wsl"
if defined RATK_WSL_DISTRO set "WSL=wsl -d %RATK_WSL_DISTRO%"
where wsl >nul 2>nul
if errorlevel 1 (
    echo ERROR: no build machine: WSL is not installed, and there is no build_host.bat
    echo ^(tools\on_build_machine.bat says what goes in it^).
    exit /b 1
)
rem wsl.exe fails with a negative code, which "if errorlevel 1" misses.
%WSL% -- true >nul 2>nul
if not "%errorlevel%"=="0" (
    echo ERROR: the WSL distro does not start, or there is none. Install one with:
    echo   wsl --install -d Ubuntu
    echo or set RATK_WSL_DISTRO to another, or use a machine reached with ssh
    echo ^(tools\on_build_machine.bat^).
    exit /b 1
)
if defined ROOT set "WSL=%WSL% -u root"
%WSL% --cd "%~dp0.." sh -c "%COMMAND%"
exit /b %errorlevel%

:ssh
if not defined RATK_BUILD_DIR (
    echo ERROR: build_host.bat does not set RATK_BUILD_DIR.
    exit /b 1
)
ssh -o ConnectTimeout=10 %RATK_BUILD_HOST% "test -f '%RATK_BUILD_DIR%/install_deps.sh'"
if errorlevel 255 (
    echo ERROR: cannot log in to %RATK_BUILD_HOST%. Is the machine running?
    exit /b 1
)
if errorlevel 1 (
    echo ERROR: %RATK_BUILD_HOST% does not have this repository in %RATK_BUILD_DIR%.
    echo Is the shared folder mounted?
    exit /b 1
)
rem As root: sudo asks for the password, so it needs a terminal (-t).
if defined ROOT (
    ssh -t %RATK_BUILD_HOST% "cd '%RATK_BUILD_DIR%' && sudo sh -c '%COMMAND%'"
) else (
    ssh %RATK_BUILD_HOST% "cd '%RATK_BUILD_DIR%' && %COMMAND%"
)
exit /b %errorlevel%
