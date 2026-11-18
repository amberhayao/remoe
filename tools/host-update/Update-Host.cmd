@echo off
setlocal
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0Update-Host.ps1" %*
set "UPDATE_EXIT_CODE=%ERRORLEVEL%"
if not "%UPDATE_EXIT_CODE%"=="0" echo Update failed. See the error above.
pause
exit /b %UPDATE_EXIT_CODE%
