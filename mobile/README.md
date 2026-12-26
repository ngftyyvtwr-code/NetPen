# NetPen 手机版（Android）

NetPen 手机版是 NetPen（Windows 桌面端，1.3.5）的安卓配套版本：**不修改、不替换桌面端程序**，而是由「Windows 电脑端桥接 + 纯 Java 安卓 App」两部分组成，让手机也能按应用 / 域名分流，并远程管理电脑上的 NetPen。

| 组成部分 | 源码位置 | 说明 |
| --- | --- | --- |
| 安卓 App（`com.netpen.mobile`） | [`android-app/`](android-app/) | `VpnService` + 自研 tun2socks 分流 + 远程管理界面 + 本机插件接口（`127.0.0.1:8799`）；纯 Java，无第三方依赖，不用 Gradle |
| 电脑端桥接（`NetPenMobileBridge.exe`） | [`bridge/NetPenMobileBridge.cs`](bridge/NetPenMobileBridge.cs) | 单文件 C#（.NET Framework 4.x）：HTTP 8788 配对 / 远程管理（转发到 `NetPenUI` 的 8787）、TCP 8789 SOCKS5 中继（强制 RFC1929 账号密码认证，转发到电脑当前 NetPen 上游）、UDP 8790 局域网自动发现 |
| 使用文档 | [`docs/使用说明.md`](docs/使用说明.md) · [`docs/异地使用与安全暴露.md`](docs/异地使用与安全暴露.md) | 安装、使用、常见问题；不在同一 Wi‑Fi 时的 frp / 端口转发方案与安全清单 |
| 随身智能体插件（`netpen_*`） | [`pocketagent-plugin/netpen_plugin.dart`](pocketagent-plugin/netpen_plugin.dart) · [`docs/随身智能体插件.md`](docs/随身智能体插件.md) | 给「随身智能体 PocketAgent」用的 9 个工具（`netpen_status` / `netpen_vpn` / `netpen_rules` / `netpen_app` / `netpen_remote_*`），通过手机本机回环接口 `127.0.0.1:8799` 管理 NetPen |

> 文档里提到的目录名与仓库位置的对应关系：`NetPen手机版.apk` 见 GitHub Releases；`电脑端\` ↔ `bridge/`；`随身智能体插件\netpen_plugin.dart` ↔ `pocketagent-plugin/netpen_plugin.dart`；`使用说明.md` 等 ↔ `docs/`。

## 主要功能

- **本机分流（Android VPN）**：打开开关后在 `tun0`（10.111.222.1/24）上接管所选 App，按 App 策略（走代理 / 直连 / 禁止）与域名规则（TLS SNI、HTTP Host、DNS 识别，支持 `*.example.com` 通配）逐连接分流；未接管的 App 完全不受影响。SOCKS5 中继只走 TCP，UDP 在代理/禁止策略下丢弃。
- **代理上游（二选一）**：
  - **自动（电脑 NetPen）**：手机与电脑在同一局域网（同一 Wi‑Fi 或手机连电脑热点）时，UDP 8790 自动发现电脑 → 输入电脑窗口上的 6 位配对码 → 中继账号密码由 App 每 15 秒自动同步，无需手填；上游跟随电脑 NetPen（桥接每 2 秒读取 NetPenRelay 的 `--socks5`，电脑切换加速器后手机自动跟随，内置 9 个加速器识别：自由猫 / Tyty / v2rayN / Clash Verge / Clash for Windows / Mihomo Party / FlClash / NekoRay / Shadowsocks）。
  - **手动 SOCKS5**：可填任意 SOCKS5 服务器、端口与可选账号密码。
- **公网地址自动识别与自动漫游**：桥接按 `--public-host` > `mobile-bridge.json` 的 `public_host=` > `frpc` 配置的 `serverAddr` > 自动检测出口公网 IP 的顺序确定公网地址并上报；手机端自动保存、自动填入手动连接框，连不上局域网地址时自动切到公网地址（反之亦然）。
- **远程管理电脑 NetPen**：查看服务状态 / 上游 / 规则、启动 / 停止 / 修复网络 / 卸载服务、一键切换上游加速器、在线编辑规则、查看统计与日志。
- **随身智能体插件接口**：App 内置一个只监听 `127.0.0.1:8799` 的 HTTP 服务，仅放行本应用、`com.pocketagent.pocket_agent`、adb shell（uid 2000）与 root，其余 403；不返回 token / 中继账号密码；`stop / netfix / uninstall` 等危险操作需带 `confirm:true`。工具清单与调用示例见 [`docs/随身智能体插件.md`](docs/随身智能体插件.md)。

## 快速开始

1. **电脑端**：保持 NetPen 桌面端正常运行 → 运行 `bridge/` 下的 `启动手机桥接.cmd`（或 `build/NetPenMobileBridge.exe`），窗口会显示 6 位配对码、中继账号密码、局域网地址、公网地址与当前上游；保持窗口开启（找不到窗口时双击 `查看配对码.cmd`）。首次运行如弹出 Windows 防火墙提示请允许访问。
2. **手机端**：安装 `NetPen手机版.apk`（Android 10+，自签名证书）→「本机分流」里点「扫描电脑并配对」→ 输入电脑窗口上的配对码，或到「远程管理」页配对。
3. 唤醒词 / 语音助手（随身智能体）：安装带 `netpen_*` 插件的随身智能体 APK，保持 NetPen 手机版在后台运行即可。

详细步骤、权限说明、常见问题（另一 VPN 占用、荣耀/华为应用启动管理、VPN 授权弹窗等）见 [`docs/使用说明.md`](docs/使用说明.md)。

## 构建

### 安卓 App（不用 Gradle）

需要 Android SDK（`build-tools;34.0.0` 与 `platforms;android-34`）、JDK 17 与 Python 3（仅用于把 `classes.dex` 打进 APK）。脚本默认路径写在 `android-app/build.ps1` 顶部（`C:\Android\sdk`、`C:\Program Files\Microsoft\jdk-17...`），按本机环境修改后：

```powershell
cd android-app
.\build.ps1        # 输出 NetPen-Mobile.apk
```

脚本依次调用 `aapt2` → `javac`（`-source 8 -target 8`）→ `d8` → `zipalign` → `apksigner`。签名密钥 `netpen-release.keystore` **不随仓库分发**，首次构建时脚本会自动用 `keytool` 生成（开发用口令），正式分发请换成自己的密钥并妥善保管。

### 电脑端桥接

Windows 自带 .NET Framework 4.x 的 `csc.exe` 即可：

```powershell
cd bridge
.\build.ps1        # 输出 build\NetPenMobileBridge.exe
```

### 随身智能体侧插件

`pocketagent-plugin/netpen_plugin.dart` 是随身智能体（PocketAgent，Flutter）`lib/plugins/` 下的插件文件；它在随身智能体侧需要配合在 `lib/tools.dart`（追加 `netpenTools` 并把 `netpen_*` 路由到 `netpenRunTool`）与系统提示里加入工具说明。若使用 Skydive DSL v2 模式，还需要在 DSL 中加 `call <工具名>` 动词。属主仓库不在本仓库内，这里只随附插件源码供对照。

## 安全说明

- 局域网内：8788 配对码同 IP 连错 5 次锁定 5 分钟；8789 中继强制 RFC1929 账号密码认证，同 IP 连续失败 15 次限速 2 秒；除 `/api/mobile/ping` 与配对接口外都需要配对令牌。
- 配对令牌、中继账号密码保存在电脑的 `%ProgramData%\NetPen\mobile-bridge.json`（不进仓库）；**该目录下的实际文件、配对码、真实公网 IP 与主机名请勿提交**，仓库内文档中的 `203.0.113.107` / `LAPTOP-DEMO` 均为示例占位。
- 异地使用（frp / 路由器端口转发）前请先读 [`docs/异地使用与安全暴露.md`](docs/异地使用与安全暴露.md)。

## 已验证环境

荣耀 RMO-AN00（Android 13）真机实测：局域网自动发现与配对、远程管理、本机分流（`curl http://example.com` 与 `https://www.baidu.com` 经电脑中继均 200）、中继强制认证与密码轮换、公网地址自动填写、随身智能体 `call netpen_status` 闭环。记录见 [`docs/使用说明.md`](docs/使用说明.md) 第五节与 [`docs/随身智能体插件.md`](docs/随身智能体插件.md)。

## 许可证

与仓库根目录一致，遵循 **Apache License 2.0**（见根目录 `LICENSE` / `NOTICE`）。