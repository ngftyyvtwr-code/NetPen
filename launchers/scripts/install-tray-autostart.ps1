#Requires -Version 5.1
<#  把 NetPenTray 加入当前用户登录自启（HKCU Run），并可选立即启动托盘。不需要管理员。 #>
param(
    [string]$ExeDir = '',
    [switch]$Remove,
    [switch]$StartNow
)
$ErrorActionPreference = 'Stop'
$runKey = 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Run'
$valueName = 'NetPenTray'
if ($Remove) {
    Remove-ItemProperty -Path $runKey -Name $valueName -ErrorAction SilentlyContinue
    Write-Host '已移除托盘自启项。'
    exit 0
}
if (-not $ExeDir) {
    $rootDir = [IO.Directory]::GetParent($PSScriptRoot).FullName
    $ExeDir = if (Test-Path -LiteralPath (Join-Path $rootDir 'NetPenTray.exe') -PathType Leaf) {
        $rootDir
    } else {
        Join-Path $rootDir 'build\Release'
    }
}
$exe = Join-Path $ExeDir 'NetPenTray.exe'
if (-not (Test-Path -LiteralPath $exe -PathType Leaf)) { throw "找不到 $exe，请检查解压目录或使用 -ExeDir 指定程序目录。" }
$exe = (Resolve-Path -LiteralPath $exe).ProviderPath
Set-ItemProperty -Path $runKey -Name $valueName -Value "`"$exe`""
Write-Host "已设置登录自启: $exe"
if ($StartNow) { Start-Process -FilePath $exe; Write-Host '已启动托盘。' }