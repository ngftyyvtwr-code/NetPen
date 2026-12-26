@echo off
chcp 65001 >nul
title NetPen 手机桥接 - 查看配对码
cd /d "%~dp0"
powershell -NoProfile -ExecutionPolicy Bypass -File "%~dp0查看配对码.ps1"
echo 按任意键关闭窗口……
pause >nul