@echo off
if not defined BUILD_DIR set "BUILD_DIR=%~dp0x64-windows"
if not defined INSTALL_DIR if exist "%BUILD_DIR%\CMakeCache.txt" (
    for /f "tokens=1,* delims==" %%A in ('findstr /B "CMAKE_INSTALL_PREFIX:" "%BUILD_DIR%\CMakeCache.txt"') do set "INSTALL_DIR=%%B"
)
if not defined INSTALL_DIR set "INSTALL_DIR=%~dp0install"
set "VCPKG_INSTALLED_DIR=%BUILD_DIR%\vcpkg_installed"
set "ROCKY_TRIPLET=x64-windows-release"
if exist "%BUILD_DIR%\CMakeCache.txt" (
    for /f "tokens=1,* delims==" %%A in ('findstr /B "VCPKG_INSTALLED_DIR:" "%BUILD_DIR%\CMakeCache.txt"') do set "VCPKG_INSTALLED_DIR=%%B"
    for /f "tokens=1,* delims==" %%A in ('findstr /B "VCPKG_TARGET_TRIPLET:" "%BUILD_DIR%\CMakeCache.txt"') do set "ROCKY_TRIPLET=%%B"
)
set "VCPKG_DEPS_DIR=%VCPKG_INSTALLED_DIR%\%ROCKY_TRIPLET%"
set "PATH=%VCPKG_DEPS_DIR%\bin;%VCPKG_DEPS_DIR%\plugins;%VCPKG_DEPS_DIR%\tools\proj;%INSTALL_DIR%\bin;%PATH%"
set "GDAL_DATA=%VCPKG_DEPS_DIR%\share\gdal"
set "PROJ_DATA=%VCPKG_DEPS_DIR%\share\proj"
set "ROCKY_FILE_PATH=%INSTALL_DIR%\share\rocky"
