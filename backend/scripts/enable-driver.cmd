@echo off
rem One-click launcher for NetPen driver setup (auto-elevates via UAC).
setlocal
"%SystemRoot%\System32\WindowsPowerShell\v1.0\powershell.exe" -NoProfile -ExecutionPolicy Bypass -File "%~dp0enable-driver.ps1"
if errorlevel 1 pause
endlocal