@echo off
setlocal

REM BUILD_DIR selects an existing bootstrap build or a new build directory.
for %%I in ("%~dp0..") do set "ROCKY_SOURCE_DIR=%%~fI"
if not defined BUILD_DIR set "BUILD_DIR=%~dp0x64-windows"
if not defined INSTALL_DIR set "INSTALL_DIR=%~dp0install"

REM Reuse the configuring CMake to avoid mixing module directories across versions.
if not defined ROCKY_CMAKE_EXE if exist "%BUILD_DIR%\CMakeCache.txt" (
    for /f "tokens=1,* delims==" %%A in ('findstr /B "CMAKE_COMMAND:INTERNAL=" "%BUILD_DIR%\CMakeCache.txt"') do (
        if exist "%%B" set "ROCKY_CMAKE_EXE=%%B"
    )
)
if not defined ROCKY_CMAKE_EXE set "ROCKY_CMAKE_EXE=cmake"

REM Respect the bootstrap variable, the standard vcpkg variable, then the existing CMake configuration.
if defined VCPKG_DIR goto toolchain_from_directory
if defined VCPKG_ROOT set "VCPKG_DIR=%VCPKG_ROOT%"
if defined VCPKG_DIR goto toolchain_from_directory

if exist "%BUILD_DIR%\CMakeCache.txt" (
    for /f "tokens=1,* delims==" %%A in ('findstr /B "CMAKE_TOOLCHAIN_FILE:" "%BUILD_DIR%\CMakeCache.txt"') do (
        set "ROCKY_TOOLCHAIN_FILE=%%B"
    )
)
if defined ROCKY_TOOLCHAIN_FILE if exist "%ROCKY_TOOLCHAIN_FILE%" goto configure

REM Use the pinned checkout when no vcpkg installation has been selected.
if exist "%~dp0vcpkg\scripts\buildsystems\vcpkg.cmake" (
    set "VCPKG_DIR=%~dp0vcpkg"
    goto toolchain_from_directory
)

REM Last, look for an installation on PATH. Never assume vcpkg is on the worktree's drive.
for /f "delims=" %%V in ('where vcpkg.exe 2^>nul') do if not defined VCPKG_DIR set "VCPKG_DIR=%%~dpV"
if defined VCPKG_DIR goto toolchain_from_directory

set "ROCKY_CONFIGURE_OPTIONS=%*"
call "%~dp0..\bootstrap-vcpkg.bat" -B "%BUILD_DIR%" -I "%INSTALL_DIR%" -Y
exit /b %ERRORLEVEL%

:toolchain_from_directory
set "ROCKY_TOOLCHAIN_FILE=%VCPKG_DIR%\scripts\buildsystems\vcpkg.cmake"
if not exist "%ROCKY_TOOLCHAIN_FILE%" goto missing_toolchain

:configure
REM Reconfiguration preserves generator, install prefix, triplet, and dependency paths from bootstrap.
REM Additional CMake options can be passed through, e.g. -DVCPKG_MANIFEST_INSTALL=OFF.
if exist "%BUILD_DIR%\CMakeCache.txt" goto reconfigure
"%ROCKY_CMAKE_EXE%" -S "%ROCKY_SOURCE_DIR%" -B "%BUILD_DIR%" -A x64 ^
    -DCMAKE_BUILD_TYPE=RelWithDebInfo ^
    -DCMAKE_INSTALL_PREFIX="%INSTALL_DIR%" ^
    -DCMAKE_TOOLCHAIN_FILE="%ROCKY_TOOLCHAIN_FILE%" ^
    -DVCPKG_OVERLAY_TRIPLETS="%ROCKY_SOURCE_DIR%\vcpkg-triplets" ^
    -DVCPKG_HOST_TRIPLET=x64-windows-release ^
    -DVCPKG_TARGET_TRIPLET=x64-windows-release %*
exit /b %ERRORLEVEL%

:reconfigure
"%ROCKY_CMAKE_EXE%" -S "%ROCKY_SOURCE_DIR%" -B "%BUILD_DIR%" -DCMAKE_TOOLCHAIN_FILE="%ROCKY_TOOLCHAIN_FILE%" %*
exit /b %ERRORLEVEL%

:missing_toolchain
echo Cannot find vcpkg. Set VCPKG_DIR or VCPKG_ROOT to its installation directory. 1>&2
exit /b 1
