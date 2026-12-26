# NetPen 手机版 · 查看当前配对码（双击 查看配对码.cmd 调用）
# 桥接可能是在后台运行、没有可见窗口；配对码会写入 %ProgramData%\NetPen\mobile-bridge.log，
# 这里读取「最近一次启动」写下的那行，并显示到窗口里。
$ErrorActionPreference = 'SilentlyContinue'
$log = Join-Path $env:ProgramData 'NetPen\mobile-bridge.log'

Write-Host ''
Write-Host '  ================ NetPen 手机版 · 当前配对码 ================' -ForegroundColor Cyan

$running = $false
try {
    $r = Invoke-WebRequest -UseBasicParsing -TimeoutSec 2 -Uri 'http://127.0.0.1:8788/api/mobile/ping'
    if ($r.Content -match 'mobile-bridge') { $running = $true }
} catch { }

if (-not $running) {
    Write-Host '  [!] 桥接当前没有运行。请先双击本目录的「启动手机桥接.cmd」。' -ForegroundColor Yellow
} elseif (Test-Path -LiteralPath $log) {
    $line = Get-Content -LiteralPath $log -Encoding UTF8 | Select-String -Pattern '桥接服务已启动，配对码' | Select-Object -Last 1
    if ($line) {
        $m = [regex]::Match($line.Line, '配对码\s*(\d{6})')
        $t = [regex]::Match($line.Line, '^\[([^\]]+)\]')
        if ($m.Success) {
            Write-Host ('  手机配对码 :  ' + $m.Groups[1].Value) -ForegroundColor Green
            if ($t.Success) { Write-Host ('  启动时间   :  ' + $t.Groups[1].Value) -ForegroundColor DarkGray }
            Write-Host '  （每次重启桥接都会变化；手机配对过一次后无需再输）' -ForegroundColor DarkGray
        }
    } else {
        Write-Host '  日志里还没有配对码记录（桥接刚启动的话请等几秒再打开本脚本）。' -ForegroundColor Yellow
    }
} else {
    Write-Host ('  找不到日志文件：' + $log) -ForegroundColor Yellow
}

Write-Host ''
Write-Host '  用法：手机打开 NetPen 手机版 →「远程管理」或「本机分流-自动」→ 扫描/刷新电脑 → 输入上面 6 位数字。' -ForegroundColor Gray
Write-Host '  ===========================================================' -ForegroundColor Cyan
Write-Host ''