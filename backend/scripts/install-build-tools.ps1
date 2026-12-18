#requires -Version 7.0
<#
  安装编译 NetPen 所需的构建环境（管理员运行，下载量约 6–10 GB）。
  - Visual Studio 2022 Community（含 MSVC、Windows SDK）
  - Windows Driver Kit (WDK)
  安装完成后还需在 Visual Studio Installer 中确认：
    “使用 C++ 的桌面开发” + “Windows 11 SDK” + “MSVC v143”
  WDK 安装后运行其 VSIX，使 VS 出现 Driver/KMDF 项目支持。
#>
$ErrorActionPreference = 'Stop'

Write-Host '==> 安装 Visual Studio 2022 Community（含 C++ 工作负载）' -ForegroundColor Cyan
winget install --id Microsoft.VisualStudio.2022.Community --exact --silent --accept-source-agreements --accept-package-agreements `
    --override "--quiet --wait --add Microsoft.VisualStudio.Workload.NativeDesktop --add Microsoft.VisualStudio.Component.Windows11SDK.22621 --add Microsoft.VisualStudio.Component.VC.Tools.x86.x64 --includeRecommended"

Write-Host '==> 安装 Windows Driver Kit' -ForegroundColor Cyan
winget install --id Microsoft.WindowsWDK --exact --silent --accept-source-agreements --accept-package-agreements

Write-Host @'

下一步：
1. 重启一次，确保 WDK 的 VS 扩展注册完成。
2. 仅在测试机/虚拟机执行（会降低驱动加载安全等级）：
     bcdedit /set testsigning on
   然后重启。成品机不要开。
3. 构建：pwsh .\build.ps1 -Configuration Release -TestSign
'@ -ForegroundColor Green
