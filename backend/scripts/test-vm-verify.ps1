# 在测试机/虚拟机里做“测试签名 + 安装 + 冒烟验证”。
# 必须管理员运行；这台真实主机若开着 Secure Boot，第一阶段会失败——
# 请改用虚拟机（关闭 Secure Boot 的 Gen1/Gen2 均可），或在固件里关掉 Secure Boot。
#
# 用法：
#   pwsh .\scripts\test-vm-verify.ps1              # 阶段一：开 testsigning、导入测试证书，然后重启
#   pwsh .\scripts\test-vm-verify.ps1 -AfterReboot # 阶段二：安装驱动、跑冒烟命令、清理
param(
    [switch]$AfterReboot,
    [string]$DriverDir = (Join-Path $PSScriptRoot '..\build\Release\driver'),
    [string]$Ctl       = (Join-Path $PSScriptRoot '..\build\Release\NetPenCtl.exe'),
    [string]$Cer       = 'E:\Dev\NetPenBuild\signing\NetPenTest.cer'
)
$ErrorActionPreference = 'Stop'
$principal = [Security.Principal.WindowsPrincipal][Security.Principal.WindowsIdentity]::GetCurrent()
if (-not $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)) { throw '需要管理员权限运行。' }

if (-not $AfterReboot) {
    Write-Host '[1/2] 开启 testsigning ...'
    bcdedit /set testsigning on | Out-Host
    if ($LASTEXITCODE -ne 0) {
        Write-Host '开启 testsigning 失败：Secure Boot 策略保护了该值。请在固件里关闭 Secure Boot，或换用虚拟机。' -ForegroundColor Red
        return
    }
    if (Test-Path $Cer) {
        Import-Certificate -FilePath $Cer -CertStoreLocation 'Cert:\LocalMachine\Root' | Out-Null
        Import-Certificate -FilePath $Cer -CertStoreLocation 'Cert:\LocalMachine\TrustedPublisher' | Out-Null
        Write-Host "已导入测试证书：$Cer -> 本机 受信任的根证书颁发机构 / 受信任的发布者"
    } else {
        Write-Host "未找到证书 $Cer，跳过导入（可自行把 NetPenTest.cer 放进该路径）" -ForegroundColor Yellow
    }
    Write-Host '阶段一完成。请重启系统，然后运行：pwsh .\scripts\test-vm-verify.ps1 -AfterReboot'
    return
}

Write-Host '[2/2] 安装并启动驱动 ...'
$sys = Join-Path $DriverDir 'NetPen.sys'
if (-not (Test-Path $sys)) { throw "找不到 $sys" }
$destDir = Join-Path $env:SystemRoot 'System32\drivers'
Copy-Item $sys (Join-Path $destDir 'NetPen.sys') -Force
Copy-Item (Join-Path $DriverDir 'NetPen.inf') (Join-Path $destDir 'NetPen.inf') -Force
Copy-Item (Join-Path $DriverDir 'netpen.cat') (Join-Path $destDir 'netpen.cat') -Force

sc.exe query NetPen >$null 2>&1
if ($LASTEXITCODE -ne 0) {
    sc.exe create NetPen type= kernel start= demand binPath= "$destDir\NetPen.sys" | Out-Host
}
sc.exe start NetPen | Out-Host
if ($LASTEXITCODE -ne 0) {
    Write-Host '驱动启动失败：确认已重启且 testsigning 生效（bcdedit /enum {current} 应显示 testsigning Yes），并看系统事件日志。' -ForegroundColor Red
    return
}
Write-Host '驱动已启动。' -ForegroundColor Green

Write-Host '--- NetPenCtl install（动态 WFP 会话，进程存活期间有效；脚本退出即清理）---'
& $Ctl install
Write-Host '--- policy notepad.exe block ---'
& $Ctl policy notepad.exe block
Write-Host '--- stats（观察 tagged 是否随新建连接增长）---'
& $Ctl stats
Write-Host '--- clean ---'
& $Ctl clean

Write-Host '冒烟结束。如需卸载驱动：sc.exe stop NetPen; sc.exe delete NetPen；并删除 System32\drivers 下三个文件。' -ForegroundColor DarkGray