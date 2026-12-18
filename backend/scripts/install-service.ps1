#Requires -Version 5.1
<#
  安装 NetPenRelay 为 Windows 服务（开机自启、失败自动重启）。需以管理员身份运行。
  用法示例：
    powershell -ExecutionPolicy Bypass -File scripts\install-service.ps1 `
      -RulesFile C:\ProgramData\NetPen\rules.txt -Socks5 127.0.0.1:7890 `
      -SocksUser myuser -SocksPass mypass
#>
param(
    [string]$ServiceName = 'NetPenRelay',
    [string]$ExeDir = (Join-Path $PSScriptRoot '..\build\Release'),
    [string]$DataDir = 'C:\ProgramData\NetPen',
    [string]$RulesFile = '',
    [string]$Socks5 = '127.0.0.1:1080',
    [string]$SocksUser = '',
    [string]$SocksPass = '',
    [string]$AuditFile = '',
    [switch]$NoStart
)
$ErrorActionPreference = 'Stop'
$isAdmin = ([Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()).IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
if (-not $isAdmin) { Write-Error '需要管理员权限：请用“以管理员身份运行”的 PowerShell 执行本脚本。' }

$ExeDir = (Resolve-Path $ExeDir).Path
$exe = Join-Path $ExeDir 'NetPenRelay.exe'
if (-not (Test-Path $exe)) { throw "找不到 $exe（先运行 scripts\build-cmd.cmd 构建）" }

New-Item -ItemType Directory -Force -Path $DataDir | Out-Null
if (-not $RulesFile) { $RulesFile = Join-Path $DataDir 'rules.txt' }
if (-not (Test-Path $RulesFile)) {
    $example = Join-Path $ExeDir 'rules.example.txt'
    if (Test-Path $example) { Copy-Item $example $RulesFile; Write-Host "已从示例创建规则文件: $RulesFile（请按需编辑）" }
}
$statsFile = Join-Path $DataDir 'stats.json'
$logFile = Join-Path $DataDir 'relay.log'
if (-not $AuditFile) { $AuditFile = Join-Path $DataDir 'audit.jsonl' }

$argList = @("`"$exe`"", '--service', '--rules', "`"$RulesFile`"", '--socks5', $Socks5,
             '--stats-file', "`"$statsFile`"", '--log-file', "`"$logFile`"",
             '--audit-file', "`"$AuditFile`"", '--verbose')
if ($SocksUser) { $argList += @('--socks5-user', "`"$SocksUser`"", '--socks5-pass', "`"$SocksPass`"") }
$binPath = ($argList -join ' ')

$svc = Get-Service -Name $ServiceName -ErrorAction SilentlyContinue
if ($svc) {
    Write-Host "已存在服务 $ServiceName，先停止并删除..."
    if ($svc.Status -ne 'Stopped') { Stop-Service -Name $ServiceName -Force -ErrorAction SilentlyContinue }
    & sc.exe delete $ServiceName | Out-Null
    Start-Sleep -Milliseconds 800
}
New-Service -Name $ServiceName -BinaryPathName $binPath -DisplayName 'NetPen Network Isolation Relay' `
    -Description 'NetPenRelay：按进程把指定软件隔离到指定网络出口（--rules 用户态策略表 / WinDivert）' `
    -StartupType Automatic | Out-Null
& sc.exe failure $ServiceName reset= 86400 actions= restart/5000/restart/5000/restart/5000 | Out-Null
Write-Host "服务已创建：$ServiceName"
Write-Host "  BinPath : $binPath"
Write-Host "  规则文件: $RulesFile"
Write-Host "  统计文件: $statsFile"
Write-Host "  日志文件: $logFile"
Write-Host "  审计文件: $AuditFile"
if (-not $NoStart) {
    Start-Service -Name $ServiceName
    Start-Sleep -Seconds 2
    $s = Get-Service -Name $ServiceName
    Write-Host "服务状态: $($s.Status)"
    if ($s.Status -ne 'Running') { Write-Warning "服务未能在 2 秒内进入 Running，请查看 $logFile" }
}
Write-Host '提示：规则文件修改后约 2 秒内自动生效（热加载），无需重启服务。'