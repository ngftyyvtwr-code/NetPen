#Requires -Version 5.1
<#  卸载 NetPenRelay 服务（不删除 C:\ProgramData\NetPen 里的规则/统计/日志文件）。管理员运行。 #>
param([string]$ServiceName = 'NetPenRelay')
$ErrorActionPreference = 'Continue'
$isAdmin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $isAdmin) { throw '需要管理员权限。' }
$svc = Get-Service -Name $ServiceName -ErrorAction SilentlyContinue
if (-not $svc) { Write-Host "服务 $ServiceName 不存在。"; exit 0 }
if ($svc.Status -ne 'Stopped') { Stop-Service -Name $ServiceName -Force -ErrorAction SilentlyContinue; Start-Sleep -Milliseconds 800 }
& sc.exe delete $ServiceName | Out-Null
Start-Sleep -Milliseconds 800
$svc = Get-Service -Name $ServiceName -ErrorAction SilentlyContinue
if ($svc) { Write-Warning "服务仍存在，请重试或重启后删除。" } else { Write-Host "服务 $ServiceName 已删除。" }