@echo off
call "%~dp0bootstrap-vcpkg.bat" %*
exit /b %errorlevel%
