@echo off
setlocal DisableDelayedExpansion
call "%~dp0..\build.cmd" test desktop_tests.cpp "%~f1"
exit /b %errorlevel%
