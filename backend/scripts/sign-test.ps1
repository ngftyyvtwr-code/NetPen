# 用当前用户证书存储里的 "NetPen Test Signing" 自签证书给驱动与 .cat 签名。
# 重建后运行；证书在 E:\Dev\NetPenBuild\signing 下留有 .cer/.pfx 备份。
param(
    [string]$ReleaseDir = (Join-Path $PSScriptRoot '..\build\Release'),
    [string]$Signtool   = 'G:\Program Files\Windows Kits\10\bin\10.0.26100.0\x64\signtool.exe'
)
$ErrorActionPreference = 'Stop'
if (-not (Test-Path $Signtool)) { throw "找不到 signtool: $Signtool（EWDK 挂载盘 G: 是否还在？）" }
# 不用 -CodeSigningCert 动态参数：从 cmd 继承的环境里该参数可能不可用。
$cert = Get-ChildItem Cert:\CurrentUser\My | Where-Object {
    $_.HasPrivateKey -and $_.Subject -match 'NetPen Test Signing'
} | Select-Object -First 1
if (-not $cert) { throw '当前用户证书存储里没有 NetPen Test Signing 证书；先重新创建测试证书。' }
$drv = Join-Path $ReleaseDir 'driver'
foreach ($f in @('NetPen.sys', 'netpen.cat')) {
    $p = Join-Path $drv $f
    & $Signtool sign /fd sha256 /sha1 $cert.Thumbprint /v $p | Out-Host
    if ($LASTEXITCODE -ne 0) { throw "签名失败: $p" }
}
Write-Host "已用测试证书签名（$($cert.Thumbprint)）：NetPen.sys, netpen.cat" -ForegroundColor Green