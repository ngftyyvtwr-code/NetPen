@echo off
rem Start NetPenUI (visual console) with elevation. Works both from the release package root and from the source tree.
setlocal
set "HERE=%~dp0"
if exist "%HERE%..\NetPenUI.exe" (set "UI=%HERE%..\NetPenUI.exe") else (set "UI=%HERE%..\build\Release\NetPenUI.exe")
if not exist "%UI%" (echo NetPenUI.exe not found: %UI% & pause & exit /b 1)
powershell -NoProfile -Command "Start-Process -FilePath '%UI%' -Verb RunAs"