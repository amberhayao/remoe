@echo off
powershell.exe -NoProfile -ExecutionPolicy Bypass -File "%~dp0Update-Host.ps1" %*
if errorlevel 1 (echo Update failed. See the error above. & pause & exit /b 1)
pause
