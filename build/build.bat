@echo off
cmake --build "%~dp0x64-windows" --config RelWithDebInfo --parallel --target install
exit /b %errorlevel%
