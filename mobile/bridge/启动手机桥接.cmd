@echo off
chcp 65001 >nul
title NetPen 手机桥接
cd /d "%~dp0"
echo 正在启动 NetPen 手机版电脑端桥接……
echo （请保持本窗口开启；关闭窗口后手机将无法远程管理电脑或借用电脑上游）
echo.
NetPenMobileBridge.exe
echo.
echo 桥接已退出。按任意键关闭窗口……
pause >nul