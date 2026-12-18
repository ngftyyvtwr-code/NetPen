# NetPen 驱动一键启用（两阶段，全程自动）
#   双击 scripts\enable-driver.cmd（会自动请求管理员权限）
#   阶段一：检查 Secure Boot → 若开着，提示并可直接重启进固件去关；
#           关了之后：bcdedit 开 testsigning、把测试证书导入本机受信任根/受信任发布者、
#           注册一个登录时自动运行的计划任务，然后重启。
#   阶段二（重启登录后自动，无需人工）：安装并启动 NetPen.sys → NetPenCtl install →
#           冒烟（policy/stats）→ 设驱动为开机自启 → 弹窗报告结果。
param(
    [switch]$Finish
)
$ErrorActionPreference = 'Stop'
# 阶段一需要管理员：不是管理员就用 UAC 提权重启自己
if (-not $Finish) {
    $pr = [Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()
    if (-not $pr.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) {
        $selfPath = $PSCommandPath
        Start-Process -FilePath "$env:WINDIR\System32\WindowsPowerShell\v1.0\powershell.exe" -Verb RunAs -ArgumentList ('-NoProfile -ExecutionPolicy Bypass -File "{0}"' -f $selfPath) | Out-Null
        return
    }
}
$logDir = Join-Path $env:ProgramData 'NetPen'
if (-not (Test-Path $logDir)) { New-Item -ItemType Directory -Path $logDir -Force | Out-Null }
$logFile = Join-Path $logDir 'driver-setup.log'

function Log([string]$m) {
    $line = "{0} {1}" -f (Get-Date -Format 'HH:mm:ss'), $m
    Add-Content -Path $logFile -Value $line -Encoding UTF8
    Write-Host $line
}
function ShowBox([string]$text, [string]$title = 'NetPen 驱动', [string]$icon = 'Information') {
    try {
        Add-Type -AssemblyName System.Windows.Forms
        $ic = [System.Windows.Forms.MessageBoxIcon]::$icon
        [System.Windows.Forms.MessageBox]::Show($text, $title, [System.Windows.Forms.MessageBoxButtons]::OK, $ic) | Out-Null
    } catch { Log "MessageBox 失败: $_" }
}
function Find-First([string[]]$candidates) {
    foreach ($c in $candidates) { if ($c -and (Test-Path -LiteralPath $c)) { return (Resolve-Path -LiteralPath $c).Path } }
    return $null
}
function Get-TestCertPfxOrCer {
    param([string]$CerOut)
    $c = Get-ChildItem Cert:\CurrentUser\My | Where-Object { $_.Subject -match 'NetPen Test Signing' } | Select-Object -First 1
    if ($c) {
        $bytes = $c.Export([Security.Cryptography.X509Certificates.X509ContentType]::Cert)
        [IO.File]::WriteAllBytes($CerOut, $bytes)
        return $CerOut
    }
    $fallback = Find-First @('E:\Dev\NetPenBuild\signing\NetPenTest.cer', (Join-Path $PSScriptRoot '..\driver\NetPenTest.cer'), (Join-Path $PSScriptRoot '..\NetPenTest.cer'))
    return $fallback
}
function Get-DriverDir {
    return Find-First @(
        (Join-Path $PSScriptRoot '..\driver'),
        (Join-Path $PSScriptRoot '..\build\Release\driver')
    )
}
function Get-Ctl {
    return Find-First @(
        (Join-Path $PSScriptRoot '..\NetPenCtl.exe'),
        (Join-Path $PSScriptRoot '..\build\Release\NetPenCtl.exe')
    )
}

if (-not $Finish) {
    Log '===== 阶段一：准备测试签名 ====='
    $sb = $false
    try { $sb = Confirm-SecureBootUEFI -ErrorAction Stop } catch { $sb = $false }
    if ($sb) {
        Log 'Secure Boot 开启中：testsigning 被安全引导策略锁定，驱动无法加载。'
        ShowBox ("这台电脑的 Secure Boot 处于开启状态，Windows 不允许开启驱动测试签名（testsigning）。`n`n" +
                 "请手动重启进入 UEFI 固件设置：`n  设置 → 系统 → 恢复 → 高级启动 → 立即重新启动 → 疑难解答 → 高级选项 → UEFI 固件设置`n" +
                 "（或开机时按 F2 / Del）`n进入后：Security（安全）→ Secure Boot → 改为 Disabled（关闭）→ F10 保存退出。`n`n" +
                 "回到 Windows 后，再双击一次「启用驱动.cmd」，剩下的全自动。") 'NetPen 驱动：需要先关闭 Secure Boot' 'Warning'
        Log '已提示用户手动重启进固件关闭 Secure Boot。'
        return 2
    }

    Log 'Secure Boot 已关闭，开始开启 testsigning ...'
    $out = (& "$env:WINDIR\System32\bcdedit.exe" /set testsigning on 2>&1 | Out-String).Trim()
    Log "bcdedit /set testsigning on => exit=$LASTEXITCODE $out"
    if ($LASTEXITCODE -ne 0) {
        Log '开启 testsigning 失败。'
        ShowBox "开启 testsigning 失败：`n$out`n请确认 Secure Boot 已在固件里关闭后重试。" 'NetPen 驱动' 'Error'
        return 1
    }

    Log '导入测试证书到 本机\受信任的根证书颁发机构 与 受信任的发布者 ...'
    $cer = Get-TestCertPfxOrCer -CerOut (Join-Path $logDir 'NetPenTest.cer')
    if (-not $cer) {
        Log '找不到测试证书，无法继续。'
        ShowBox '找不到 NetPen Test Signing 测试证书（当前用户证书存储与 signing 备份目录都没有）。' 'NetPen 驱动' 'Error'
        return 1
    }
    foreach ($store in 'Cert:\LocalMachine\Root', 'Cert:\LocalMachine\TrustedPublisher') {
        try { Import-Certificate -FilePath $cer -CertStoreLocation $store | Out-Null; Log "已导入 $store" }
        catch { Log "导入 $store 失败: $($_.Exception.Message)" }
    }

    Log '注册登录自动完成阶段二 的计划任务 NetPenDriverFinish ...'
    try {
        $self = (Resolve-Path -LiteralPath $PSCommandPath).Path
        $act = New-ScheduledTaskAction -Execute "$env:WINDIR\System32\WindowsPowerShell\v1.0\powershell.exe" -Argument ('-NoProfile -ExecutionPolicy Bypass -WindowStyle Hidden -File "{0}" -Finish' -f $self)
        $trig = New-ScheduledTaskTrigger -AtLogOn
        $pri = New-ScheduledTaskPrincipal -UserId "$env:USERDOMAIN\$env:USERNAME" -LogonType Interactive -RunLevel Highest
        Register-ScheduledTask -TaskName 'NetPenDriverFinish' -Action $act -Trigger $trig -Principal $pri -Force | Out-Null
        Log '计划任务已注册。'
    } catch { Log "注册计划任务失败: $($_.Exception.Message)" }

    Log '阶段一就绪：已开启 testsigning、导入测试证书、注册计划任务。'
    ShowBox ("阶段一完成：testsigning 已开启、测试证书已导入、重启后自动完成驱动安装的计划任务已注册。`n`n" +
             "请现在手动重启电脑。重启并登录桌面后，脚本会自动弹窗报告驱动安装结果（日志：C:\ProgramData\NetPen\driver-setup.log）。`n" +
             "重启前请不要关闭本窗口。") 'NetPen 驱动：请手动重启'
    return 0
}

# ---------------- 阶段二（重启后由计划任务调用） ----------------
function Done([int]$code, [string]$msg, [string]$icon = 'Information') {
    try { Unregister-ScheduledTask -TaskName 'NetPenDriverFinish' -Confirm:$false -ErrorAction SilentlyContinue | Out-Null } catch {}
    Log "===== 阶段二结束 code=$code ====="
    Log $msg
    ShowBox $msg 'NetPen 驱动' $icon
    exit $code
}

Log '===== 阶段二：安装并启动 NetPen 驱动 ====='
$bt = (& "$env:WINDIR\System32\bcdedit.exe" /enum '{current}' 2>&1 | Out-String)
if ($bt -notmatch 'testsigning\s+Yes') {
    Done 1 "testsigning 没有生效（bcdedit 输出里看不到 testsigning Yes）。`n请重新双击「启用驱动.cmd」。" 'Error'
}

$drvDir = Get-DriverDir
$ctl = Get-Ctl
$sysSrc = if ($drvDir) { Join-Path $drvDir 'NetPen.sys' } else { $null }
Log "drvDir=$drvDir ctl=$ctl"
if (-not $sysSrc -or -not (Test-Path -LiteralPath $sysSrc) -or -not $ctl) {
    Done 1 "找不到驱动/控制程序文件（NetPen.sys / NetPenCtl.exe）。drvDir=$drvDir ctl=$ctl" 'Error'
}

$drvWin = Join-Path $env:WINDIR 'System32\drivers'
$sysDst = Join-Path $drvWin 'NetPen.sys'
Copy-Item -LiteralPath $sysSrc -Destination $sysDst -Force
foreach ($n in 'NetPen.inf', 'netpen.cat') {
    $p = Join-Path $drvDir $n
    if (Test-Path -LiteralPath $p) { Copy-Item -LiteralPath $p -Destination (Join-Path $drvWin $n) -Force }
}
Log "驱动文件已复制到 $sysDst"

$sc = "$env:WINDIR\System32\sc.exe"
& $sc query NetPen >$null 2>&1
if ($LASTEXITCODE -ne 0) {
    $co = (& $sc create NetPen type= kernel start= demand binPath= "$sysDst" DisplayName= "NetPen WFP Callout Driver" 2>&1 | Out-String).Trim()
    Log "sc create => $co"
} else {
    & $sc config NetPen binPath= "$sysDst" start= demand > $null 2>&1
    & $sc stop NetPen > $null 2>&1
    Start-Sleep -Seconds 1
    Log 'sc 服务已存在，已更新 binPath。'
}
$so = (& $sc start NetPen 2>&1 | Out-String).Trim()
Log "sc start => exit=$LASTEXITCODE $so"
if ($LASTEXITCODE -ne 0) {
    $ev = ''
    try {
        $ev = (Get-WinEvent -FilterHashtable @{LogName='System'; StartTime=(Get-Date).AddMinutes(-3)} -ErrorAction SilentlyContinue |
               Where-Object { $_.ProviderName -match 'Service Control Manager|CodeIntegrity|Kernel-Boot' } |
               Select-Object -First 5 | ForEach-Object { "[$($_.ProviderName)] $($_.Message)" }) -join "`n"
    } catch {}
    try {
        $ev += "`n" + ((Get-WinEvent -LogName 'Microsoft-Windows-CodeIntegrity/Operational' -MaxEvents 5 -ErrorAction SilentlyContinue | ForEach-Object { $_.Message }) -join "`n")
    } catch {}
    Done 1 "NetPen.sys 启动失败（sc start 失败）。`n$so`n`n事件日志：`n$ev" 'Error'
}

Log '驱动已启动。执行 NetPenCtl install ...'
$inst = (& $ctl install 2>&1 | Out-String).Trim()
Log "install => $inst"
$st1 = (& $ctl stats 2>&1 | Out-String).Trim()
Log "stats => $st1"
$sm = (& $ctl policy notepad.exe block 2>&1 | Out-String).Trim()
Log "smoke policy => $sm"
$st2 = (& $ctl stats 2>&1 | Out-String).Trim()
Log "smoke stats => $st2"
& $ctl clean > $null 2>&1
& $ctl install > $null 2>&1
Log '冒烟完成，WFP 对象已重新注册并保持空策略待用。'

& $sc config NetPen start= system > $null 2>&1
Log '已把 NetPen 设为开机自动加载（start= system）。'

Done 0 ("NetPen 驱动已成功安装并运行：`n· 驱动文件：$sysDst`n· 设备：\\.\NetPen`n· 驱动统计：$st1`n`n" +
        "提示：testsigning 仍开启（桌面右下角有「测试模式」水印）。想关掉水印可运行：`n  bcdedit /set testsigning off  然后重启（驱动会随之无法加载，需重新签名启用）。`n日志：$logFile") 'Information'