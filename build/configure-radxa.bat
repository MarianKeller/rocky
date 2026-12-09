@echo off
where wsl.exe >nul 2>&1 || (
    echo Error: WSL is required for the Radxa Linux cross-build.
    exit /b 1
)
if not defined ROCKY_WSL_DISTRO set "ROCKY_WSL_DISTRO=Ubuntu"
for /f "usebackq delims=" %%I in (`wsl.exe -d "%ROCKY_WSL_DISTRO%" -- wslpath -a "%~dp0.."`) do set "ROCKY_WSL_ROOT=%%I"
if not defined ROCKY_WSL_ROOT (
    echo Error: WSL distribution "%ROCKY_WSL_DISTRO%" is not available.
    echo Install it with: wsl --install -d Ubuntu
    exit /b 1
)
wsl.exe -d "%ROCKY_WSL_DISTRO%" -- bash -lc "cd '%ROCKY_WSL_ROOT%' && bash build/configure-radxa.sh"
exit /b %errorlevel%
