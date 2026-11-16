@echo off
setlocal
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0build.ps1"
set "result=%errorlevel%"
if "%result%"=="0" (echo Built: bin\WardogsLite.exe and bin\WardogsTools.exe) else (echo Build failed. See errors above; Visual Studio C++ tools and Windows SDK are required.)
pause
exit /b %result%
