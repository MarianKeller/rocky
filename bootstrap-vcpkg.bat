@echo off
setlocal EnableExtensions

set "SOURCE_DIR=%~dp0"
set "BUILD_DIR=%~dp0build\x64-windows"
set "INSTALL_DIR=%~dp0build\install"
set "GENERATOR=Visual Studio 17 2022"
set "ARCHITECTURE=x64"
set "AUTO_YES=0"

:parse_args
if "%~1"=="" goto args_done
if /I "%~1"=="-S" (
    set "SOURCE_DIR=%~2"
    shift
    shift
    goto parse_args
)
if /I "%~1"=="-B" (
    set "BUILD_DIR=%~2"
    shift
    shift
    goto parse_args
)
if /I "%~1"=="-I" (
    set "INSTALL_DIR=%~2"
    shift
    shift
    goto parse_args
)
if /I "%~1"=="-G" (
    set "GENERATOR=%~2"
    shift
    shift
    goto parse_args
)
if /I "%~1"=="-A" (
    set "ARCHITECTURE=%~2"
    shift
    shift
    goto parse_args
)
if /I "%~1"=="-Y" (
    set "AUTO_YES=1"
    shift
    goto parse_args
)
echo Error: unknown option "%~1".
goto usage

:args_done
for %%I in ("%SOURCE_DIR%") do set "SOURCE_DIR=%%~fI"
for %%I in ("%BUILD_DIR%") do set "BUILD_DIR=%%~fI"
for %%I in ("%INSTALL_DIR%") do set "INSTALL_DIR=%%~fI"

if not exist "%SOURCE_DIR%\vcpkg.json" (
    echo Error: no vcpkg.json was found in "%SOURCE_DIR%".
    exit /b 1
)
where cmake.exe >nul 2>&1 || (echo Error: CMake is not on PATH.& exit /b 1)
if not defined VULKAN_SDK (
    echo Error: VULKAN_SDK is not set.
    echo Install Vulkan SDK 1.3.268 or newer from https://vulkan.lunarg.com/sdk/home
    exit /b 1
)

if not defined VCPKG_DIR set "VCPKG_DIR=%SOURCE_DIR%\build\vcpkg"
for %%I in ("%VCPKG_DIR%") do set "VCPKG_DIR=%%~fI"
if not exist "%VCPKG_DIR%\scripts\buildsystems\vcpkg.cmake" (
    if exist "%VCPKG_DIR%" (
        echo Error: "%VCPKG_DIR%" exists but is not a vcpkg checkout.
        exit /b 1
    )
    echo Cloning vcpkg 2026.02.27 into "%VCPKG_DIR%"...
    git clone --branch 2026.02.27 https://github.com/microsoft/vcpkg.git "%VCPKG_DIR%" || exit /b 1
)
if not exist "%VCPKG_DIR%\vcpkg.exe" (
    call "%VCPKG_DIR%\bootstrap-vcpkg.bat" -disableMetrics || exit /b 1
)

echo.
echo Source location  = %SOURCE_DIR%
echo Build location   = %BUILD_DIR%
echo Install location = %INSTALL_DIR%
echo vcpkg location   = %VCPKG_DIR%
echo Generator        = %GENERATOR%
echo Architecture     = %ARCHITECTURE%
echo.
if "%AUTO_YES%"=="0" (
    choice /C YN /M "Configure the Windows development build"
    if errorlevel 2 exit /b 0
)

cmake -S "%SOURCE_DIR%" -B "%BUILD_DIR%" ^
    -G "%GENERATOR%" -A "%ARCHITECTURE%" ^
    -DCMAKE_INSTALL_PREFIX="%INSTALL_DIR%" ^
    -DCMAKE_TOOLCHAIN_FILE="%VCPKG_DIR%\scripts\buildsystems\vcpkg.cmake" ^
    -DVCPKG_MANIFEST_DIR="%SOURCE_DIR%" ^
    -DVCPKG_OVERLAY_TRIPLETS="%SOURCE_DIR%\vcpkg-triplets" ^
    -DVCPKG_TARGET_TRIPLET=x64-windows-release ^
    -DVCPKG_HOST_TRIPLET=x64-windows-release %ROCKY_CONFIGURE_OPTIONS%
if errorlevel 1 exit /b %errorlevel%
echo.
echo Configuration complete. Build with build\build.bat.
exit /b 0

:usage
echo Usage: bootstrap-vcpkg.bat [-S source] [-B build] [-I install] [-G generator] [-A architecture] [-Y]
exit /b 2
