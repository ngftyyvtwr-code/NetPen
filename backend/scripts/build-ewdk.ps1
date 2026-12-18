#requires -Version 7.0
<#
  用 E 盘免安装的 EWDK 构建 NetPen（无需 Visual Studio / WDK 安装、无需管理员）。
  用法：pwsh .\scripts\build-ewdk.ps1 [-Configuration Release] [-EwdkRoot E:\Dev\NetPenBuild\EWDK]
#>
param(
    [ValidateSet('Debug','Release')] [string]$Configuration = 'Release',
    [string]$EwdkRoot = 'E:\Dev\NetPenBuild\EWDK'
)

$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$sln  = Join-Path $root 'NetPen.sln'
# LaunchBuildEnv.cmd 以 cmd /k 打开交互窗口，脚本内改用非交互的 SetupBuildEnv.cmd。
$launcher = Join-Path $EwdkRoot 'BuildEnv\SetupBuildEnv.cmd'
if (-not (Test-Path $launcher)) { throw "未找到 $launcher，请先挂载或解压 EWDK（可用 -EwdkRoot 指定盘符）" }

$log = Join-Path $root "build\build-$Configuration.log"
New-Item -ItemType Directory -Force -Path (Split-Path $log) | Out-Null

# EWDK 的环境由 SetupBuildEnv.cmd 建立；它以 -winsdk=none 启动，SDK 的 um/ucrt 头文件与库
# 需要在这里显式补回，否则用户态项目找不到 fwpmu.h / winsock。
$kitsInc = Join-Path $EwdkRoot 'Program Files\Windows Kits\10\Include\10.0.26100.0'
$kitsLib = Join-Path $EwdkRoot 'Program Files\Windows Kits\10\Lib\10.0.26100.0'
$cmdline = "`"$launcher`" amd64 && " +
           "set `"INCLUDE=$kitsInc\um;$kitsInc\shared;$kitsInc\ucrt;%INCLUDE%`" && " +
           "set `"LIB=$kitsLib\um\x64;$kitsLib\ucrt\x64;%LIB%`" && " +
           "msbuild `"$sln`" /m /p:Configuration=$Configuration /p:Platform=x64 /v:minimal /nologo"
Write-Host "构建中（EWDK: $EwdkRoot）..." -ForegroundColor Cyan
cmd.exe /c $cmdline *>&1 | Tee-Object -FilePath $log
if ($LASTEXITCODE -ne 0) { throw "构建失败，日志：$log" }

Write-Host "`n产物：" -ForegroundColor Green
Get-ChildItem "$root\build\$Configuration" -Recurse -Include *.sys,*.exe,*.cat,*.inf -ErrorAction SilentlyContinue |
    ForEach-Object { $_.FullName }
