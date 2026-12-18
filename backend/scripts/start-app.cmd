@echo off
rem Start NetPenApp (native Win32 desktop console, no browser needed) with elevation.
setlocal
set "HERE=%~dp0"
if exist "%HERE%..\NetPenApp.exe" (set "APP=%HERE%..\NetPenApp.exe") else (set "APP=%HERE%..\build\Release\NetPenApp.exe")
if not exist "%APP%" (echo NetPenApp.exe not found: %APP% & pause & exit /b 1)
powershell -NoProfile -Command "Start-Process -FilePath '%APP%' -Verb RunAs"