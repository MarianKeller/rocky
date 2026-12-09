@echo off
call "%~dp0..\bootstrap-vcpkg.bat" -S "%~dp0.." -B "%~dp0x64-windows" -I "%~dp0install" -Y
exit /b %errorlevel%
