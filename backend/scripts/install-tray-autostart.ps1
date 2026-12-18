#Requires -Version 5.1
<#  把 NetPenTray 加入当前用户登录自启（HKCU Run），并可选立即启动托盘。不需要管理员。 #>
param(
    [string]$ExeDir = (Join-Path $PSScriptRoot '..\build\Release'),
    [switch]$Remove,
    [switch]$StartNow
)
$ErrorActionPreference = 'Stop'
$exe = Join-Path (Resolve-Path $ExeDir).Path 'NetPenTray.exe'
$runKey = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'
$valueName = 'NetPenTray'
if ($Remove) {
    Remove-ItemProperty -Path $runKey -Name $valueName -ErrorAction SilentlyContinue
    Write-Host '已移除托盘自启项。'
    exit 0
}
if (-not (Test-Path $exe)) { throw "找不到 $exe（先构建）" }
Set-ItemProperty -Path $runKey -Name $valueName -Value "`"$exe`""
Write-Host "已设置登录自启: $exe"
if ($StartNow) { Start-Process -FilePath $exe; Write-Host '已启动托盘。' }