@echo off
setlocal
REM Match configure.bat and allow a build directory selected by bootstrap.
if not defined BUILD_DIR set "BUILD_DIR=%~dp0x64-windows"
REM Use the CMake executable that configured this tree when it is still installed.
if not defined ROCKY_CMAKE_EXE if exist "%BUILD_DIR%\CMakeCache.txt" (
    for /f "tokens=1,* delims==" %%A in ('findstr /B "CMAKE_COMMAND:INTERNAL=" "%BUILD_DIR%\CMakeCache.txt"') do (
        if exist "%%B" set "ROCKY_CMAKE_EXE=%%B"
    )
)
if not defined ROCKY_CMAKE_EXE set "ROCKY_CMAKE_EXE=cmake"
"%ROCKY_CMAKE_EXE%" --build "%BUILD_DIR%" --config RelWithDebInfo --parallel --target install %*
exit /b %ERRORLEVEL%
