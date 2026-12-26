# 构建 NetPen 手机版电脑端桥接（NetPenMobileBridge.exe，.NET Framework 4.x，单文件）
# 输出到 .\build\NetPenMobileBridge.exe（已被 .gitignore 忽略）
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent $MyInvocation.MyCommand.Path
$csc = Join-Path $env:WINDIR 'Microsoft.NET\Framework64\v4.0.30319\csc.exe'
if (-not (Test-Path $csc)) { throw "未找到 .NET Framework 4.x 的 csc.exe：$csc" }

$out = Join-Path $root 'build'
New-Item -ItemType Directory -Force -Path $out | Out-Null

& $csc /nologo /optimize+ /target:winexe "/out:$out\NetPenMobileBridge.exe" "$root\NetPenMobileBridge.cs"
if ($LASTEXITCODE -ne 0) { throw "csc 编译失败" }

Get-Item "$out\NetPenMobileBridge.exe" | Select-Object FullName, Length