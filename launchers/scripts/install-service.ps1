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
    [string]$ExeDir = '',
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

if (-not $ExeDir) {
    $rootDir = [IO.Directory]::GetParent($PSScriptRoot).FullName
    $ExeDir = if (Test-Path -LiteralPath (Join-Path $rootDir 'NetPenRelay.exe') -PathType Leaf) {
        $rootDir
    } else {
        Join-Path $rootDir 'build\Release'
    }
}
$exe = Join-Path $ExeDir 'NetPenRelay.exe'
if (-not (Test-Path -LiteralPath $exe -PathType Leaf)) { throw "找不到 $exe，请检查解压目录或使用 -ExeDir 指定程序目录。" }
$exe = (Resolve-Path -LiteralPath $exe).ProviderPath
$ExeDir = [IO.Path]::GetDirectoryName($exe)

New-Item -ItemType Directory -Force -Path $DataDir | Out-Null
$DataDir = (Resolve-Path -LiteralPath $DataDir).ProviderPath
if (-not $RulesFile) { $RulesFile = Join-Path $DataDir 'rules.txt' }
if (-not $AuditFile) { $AuditFile = Join-Path $DataDir 'audit.jsonl' }
if (-not (Test-Path -LiteralPath $RulesFile)) {
    $example = Join-Path $ExeDir 'rules.example.txt'
    if (Test-Path -LiteralPath $example) { Copy-Item -LiteralPath $example -Destination $RulesFile; Write-Host "已从示例创建规则文件: $RulesFile（请按需编辑）" }
}
if (-not (Test-Path -LiteralPath $RulesFile -PathType Leaf)) { throw "未找到规则文件 $RulesFile" }
$RulesFile = (Resolve-Path -LiteralPath $RulesFile).ProviderPath
$AuditFile = [IO.Path]::GetFullPath($AuditFile)
$active = 0
$lineNumber = 0
$raw = [Text.UTF8Encoding]::new($false, $true).GetString([IO.File]::ReadAllBytes($RulesFile))
if ($raw.Length -gt 0 -and $raw[0] -eq [char]0xfeff) { $raw = $raw.Substring(1) }
if ($raw.IndexOf([char]0) -ge 0 -or $raw -match '\r(?!\n)') { throw '规则文件包含无效字符或换行。' }
foreach ($row in ($raw -split '\r?\n')) {
    $lineNumber++
    $line = $row.Trim()
    if (-not $line -or $line.StartsWith('#')) { continue }
    if ($line.StartsWith('@')) {
        if ($line -match '^@default[ \t]+(?i:allow|deny|ask|direct)$') { continue }
        if ($line -match '^@ask-timeout[ \t]+(?<sec>[0-9]{1,2})$' -and [int]$Matches.sec -ge 1 -and [int]$Matches.sec -le 60) { continue }
        if ($line -match '^@template[ \t]+(?:codex|claude|cursor)[ \t]+(?:"(?<app>[^"]+)"|[^\s"]+)$') {
            if (-not $Matches.app -or $Matches.app.Trim()) { continue }
        }
        if ($line -match '^@domain[ \t]+(?:"(?<app>[^"]+)"|[^\s"]+)[ \t]+(?<pat>\*|(?:\*\.)?[A-Za-z0-9_-]{1,63}(?:\.[A-Za-z0-9_-]{1,63})*\.?)[ \t]+(?:allow|deny|ask|direct)$') {
            if ((-not $Matches.app -or $Matches.app.Trim()) -and $Matches.pat.TrimEnd('.').Length -le 253) { continue }
        }
        throw "规则文件第 $lineNumber 行域名策略格式错误，原有服务未更改。"
    }
    if ($line -notmatch '^(?:"(?<quoted>[^"]+)"|[^\s"]+)[ \t]+(?:(?:direct|block)|proxy[ \t]+(?<port>[0-9]{1,5}))$') {
        throw "规则文件第 $lineNumber 行格式错误，原有服务未更改。"
    }
    if (($Matches.quoted -and -not $Matches.quoted.Trim()) -or
        ($Matches.port -and ([int]$Matches.port -lt 1 -or [int]$Matches.port -gt 65535))) {
        throw "规则文件第 $lineNumber 行程序名或端口错误，原有服务未更改。"
    }
    $active++
}
if ($active -eq 0) { throw "规则文件至少需要一条有效规则。原有服务未更改。" }
if ($Socks5 -notmatch '^(?<host>[^\s"\\/?#@]+):(?<port>[0-9]{1,5})$' -or [int]$Matches.port -lt 1 -or [int]$Matches.port -gt 65535) {
    throw '请提供有效的上游地址和端口。'
}
$address = $Matches.host
if ($address.IndexOfAny([char[]]'[]:') -ge 0) {
    if ($address.StartsWith('[') -and $address.EndsWith(']')) {
        $address = $address.Substring(1, $address.Length - 2)
    }
    $parsed = $null
    if ($address.IndexOfAny([char[]]'[]') -ge 0 -or -not [Net.IPAddress]::TryParse($address, [ref]$parsed) -or
        $parsed.AddressFamily -ne [Net.Sockets.AddressFamily]::InterNetworkV6) {
        throw 'IPv6 上游地址无效，请使用 [::1]:1080 这样的格式。'
    }
}
if ($SocksUser -match '[\r\n"]|\\$' -or $SocksPass -match '[\r\n"]|\\$') {
    throw '此脚本不支持凭据内的双引号、换行或末尾的反斜杠，请改用桌面端。'
}
if ([Text.Encoding]::UTF8.GetByteCount($SocksUser) -gt 255 -or [Text.Encoding]::UTF8.GetByteCount($SocksPass) -gt 255) { throw '用户名、密码各自不能超过 255 字节。' }
if ($SocksPass -and -not $SocksUser) { throw "填写了密码，请同时提供用户名。" }
if ($SocksUser) { Write-Warning '凭据将在服务启动参数中以明文保存。' }
$statsFile = Join-Path $DataDir 'stats.json'
$logFile = Join-Path $DataDir 'relay.log'

if ($AuditFile -in @($RulesFile,$statsFile,$logFile,$exe) -or $RulesFile -in @($statsFile,$logFile,$exe)) {
    throw '审计、规则、统计、日志和程序需要分别使用不同文件，原有服务未更改。'
}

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
Write-Host "  服务程序: $exe"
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
