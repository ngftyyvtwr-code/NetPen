#requires -Version 7.0
<#
  安装并启动 NetPen 驱动（管理员，测试机/虚拟机）。
  用法：pwsh .\scripts\install-driver.ps1 [-Configuration Release]
  卸载：pnputil /delete-driver <发布的 inf 名> /uninstall /force；或 sc delete NetPen。
#>
param([ValidateSet('Debug','Release')] [string]$Configuration = 'Release')
$ErrorActionPreference = 'Stop'
$root = Split-Path $PSScriptRoot -Parent
$pkg = "$root\build\$Configuration\driver"

if (-not (Test-Path "$pkg\NetPen.sys")) { throw "未找到 $pkg\NetPen.sys，请先构建" }

# 先复制到系统驱动目录，避免从用户目录加载内核镜像。
$dest = "$env:WINDIR\System32\drivers\NetPen"
New-Item -ItemType Directory -Force -Path $dest | Out-Null
Copy-Item "$pkg\NetPen.sys" $dest -Force
if (Test-Path "$pkg\NetPen.inf") { Copy-Item "$pkg\NetPen.inf" $dest -Force }
if (Test-Path "$pkg\netpen.cat") { Copy-Item "$pkg\netpen.cat" $dest -Force }

sc.exe create NetPen type= kernel start= demand binPath= "$dest\NetPen.sys" | Out-Host
sc.exe start NetPen | Out-Host
if ($LASTEXITCODE -ne 0) { Write-Host '启动失败：检查 testsigning、签名与系统日志（事件查看器 → 系统）。' -ForegroundColor Red }

Write-Host '接着运行：NetPenCtl.exe install  （注册 WFP 过滤器）' -ForegroundColor Green
