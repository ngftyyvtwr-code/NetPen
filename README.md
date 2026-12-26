# NetPen 1.3.5 · 方案 v1 用户态优化版（Windows x64）

本版在 1.3.4 基础上修复了「连上 Wi‑Fi 后拿不到 IPv4（169.254.x）、校园网/强制门户认证页不弹出」的问题，并在桌面端「服务设置」与网页控制台新增「修复网络」按钮；其余功能与 1.3.4 一致。旧版本目录与对应 ZIP 完整保留，可随时回退。

NetPenCtl、NetPenTray、WinDivert 2.2.2-A 与旧驱动沿用原组件，未重新编译或重签驱动；浏览器扩展已更新为 1.1.3（新增 `nativeMessaging` 权限）并用原签名密钥重新打包（扩展 ID 不变）。驱动源码目录中的协议 v2（WFP 重定向 / 内核进程树 / UDP 53）不在本发布二进制内，发布运行时继续使用默认 `--rules` 用户态模式。

## 目录

| 位置 | 内容 |
| --- | --- |
| `NetPenApp.exe` | 原生 Win32 控制台（1.3.5）：规则编辑/分组、加速器适配与上游点选菜单、「修复网络」按钮、开机自启动、扩展注册与上游同步、本地消息桥接、ask 确认弹窗 |
| `NetPenUI.exe` | 本地网页控制台 + 编译进 EXE 的 HTML/CSS/JS（1.3.5，服务设置页含「修复网络」） |
| `NetPenRelay.exe` | 转发后端（1.3.5）：进程树、域名策略、SNI 嗅探、审计、物理网卡直连、IOCP 数据面、ask 客户端；抓包过滤排除 DHCP/DHCPv6 |
| `NetPenCtl.exe` / `NetPenTray.exe` | 沿用原版的服务控制与托盘组件 |
| `extension\` | Chrome / Edge Manifest V3 扩展（源文件 + `NetPen-SiteSplit.crx`，1.1.3，内置 61 条站点规则，自动连接本地软件） |
| `scripts\` | 安装/卸载服务、驱动启用、托盘自启动脚本 |
| `driver\` / `WinDivert*` | 原始驱动与 WinDivert 2.2.2-A 运行时文件 |
| `README.md` / `TESTS.md` | 使用说明与验证记录 |
| `LICENSE` / `NOTICE` / `THIRD_PARTY_NOTICES.md` | Apache-2.0 许可证、版权声明与第三方组件声明 |

源码包另含 `desktop\`、`web\`、`shared\`、`backend\`、`extension\`、`launchers\`、`third_party\WinDivert\`、`native-tests\`、`web-tests\`、`web-api-tests\`、`ext-tests\`、`launcher-tests\`、`results\`、`build.cmd`、`run_checks.py`、`package.py`。

## 手机版（Android）· `mobile/`

`mobile/` 是 NetPen 的安卓配套版（不修改、不替换桌面端）：Windows 电脑端桥接（`mobile\bridge\`，HTTP 8788 配对/远程管理、TCP 8789 强制账号密码认证的 SOCKS5 中继、UDP 8790 局域网发现）+ 纯 Java 安卓 App（`mobile\android-app\`，`VpnService` + 自研 tun2socks 按应用/域名分流、远程管理电脑 NetPen、公网地址自动识别与自动漫游），并为「随身智能体 PocketAgent」提供本机插件接口（`127.0.0.1:8799`）与 `netpen_*` 插件源码。使用说明、构建方式与安全说明见 [`mobile/README.md`](mobile/README.md)。

## 许可证

本项目以 **Apache License 2.0** 发布，版权归 NetPen Contributors 所有，完整条款见根目录 `LICENSE`，版权与归属声明见 `NOTICE`。

- 你可以自由使用、修改、分发本项目和衍生作品，但需保留 `LICENSE`、`NOTICE` 及版权声明，修改过的文件需注明变更；Apache-2.0 同时包含明确的专利授权条款。
- Apache-2.0 不授予使用 NetPen 名称、图标或商标来冒充官方版本的权利（许可证第 6 条）；分发修改版时请更换名称与图标，避免与官方发布混淆。
- 随包分发的 **WinDivert 2.2.2** 不受 Apache-2.0 重新许可，仍按其自带的 LGPLv3 / GPLv2 双许可提供，详见 `THIRD_PARTY_NOTICES.md` 与 `licenses/WinDivert-LICENSE.txt`（源码包为 `third_party/WinDivert/LICENSE`）。

## 1.3.5 相对 1.3.4 的改动

### 修复中继吞掉 DHCP、连上 Wi‑Fi 后拿不到地址与认证页不弹

- **根因**：NetPenRelay 的用户态 WinDivert 抓包过滤器（`outbound and !loopback and (tcp or udp)`）会把 DHCP 广播/单播也收进来再回注，导致 `ipconfig /renew` 超时、网卡停在 `169.254.x`、没有 IPv4 默认网关；Windows 的联网探测（NCSI）走不出去，强制门户认证页也就不会弹出。
- **过滤器排除 DHCP/DHCPv6**：抓包过滤器改为排除 UDP 67/68/546/547 端口，`ProcessOutPacket` 对命中 DHCP 端口的报文也会直接放行，不参与分流与回注。修复后服务运行中 `ipconfig /renew` 正常拿到地址。
- **新增「修复网络」按钮**：桌面端「服务设置 → 服务管理」卡片与网页控制台服务管理对话框均有该按钮：
  - 网卡已有有效 IPv4 与网关时：不重置 DHCP（避免打断已认证的会话），只探测认证页并提示结果；
  - 网卡异常（169.254.x / 无地址 / 无网关）时：临时停止 NetPenRelay → 只对异常网卡执行 release/renew → 自动重启服务 → 探测是否需要网页认证，并弹窗说明修复结果；
  - 检测到强制门户时自动打开认证页：会对 302 的跳转地址做校验，排除 `msftconnecttest.com`、`msn.com` 等微软系域名（避免点到后跳到 msn），无法直接识别登录页时改为打开普通 http 地址触发网关劫持。
- 桌面单测新增认证页地址判定用例（共 39 项），网页 API 离线测试 69 项。

## 1.3.4 相对 1.3.3 的改动

### 桌面端可直接点选上游加速器

- **选择加速器菜单**：在“服务设置 → 上游代理”卡片右上角新增「选择加速器 ▼」按钮。菜单第一项为“自动检测（使用本机已运行的加速器）”，其后按自动检测优先级列出 9 个已适配加速器：自由猫（默认 7897）、Tyty（9674）、v2rayN（10808）、Clash Verge（7897）、Clash for Windows（7890）、Mihomo Party（7890）、FlClash（7890）、NekoRay（2080）、Shadowsocks（1080）。
- **实时端口与状态**：菜单项优先读取本机加速器配置中的实际端口，读不到时回退默认端口；同时探测端口是否监听，显示“运行中 / 未运行”。菜单顶部显示当前上游。
- **选择后自动填入**：选择具体加速器后，SOCKS5 地址自动填为 `127.0.0.1:<端口>` 并锁定为手动选择，状态栏提示“已选择 …；点击「安装 / 更新服务」后生效”；选择“自动检测”会立即重新扫描本机已运行的加速器端口。
- **扩展跟随**：浏览器扩展仍通过本地消息桥接读取服务当前 `--socks5`，切换加速器并更新服务后无需在扩展里改端口；打开一次扩展弹窗或重启浏览器即可刷新 PAC。

## 1.3.3 相对 1.3.2 的改动

### 扩展自动连接本地 NetPen 软件

- **原生消息桥接**：桌面端注册扩展时在 `%LOCALAPPDATA%\NetPen\bridge\com.netpen.bridge.json` 写入 Chrome/Edge 原生消息主机清单（`path` 指向当前 `NetPenApp.exe`，`allowed_origins` 仅允许扩展 ID `bnnemjegabibklaplmmojmahbaaegpdj`），并写入 `HKCU\Software\Microsoft\Edge\NativeMessagingHosts\com.netpen.bridge`（Chrome 对应路径）；关闭“自动注册浏览器扩展”时一起清理。
- **自动读取相关信息**：`NetPenApp.exe` 收到浏览器传入的扩展来源参数后进入本地桥接模式（不弹窗、不申请管理员），通过 stdio 长协议返回 `ok/appVersion/socks5/proxyString/listening/serviceState` 等 JSON。上游优先取服务配置的 `--socks5`；若未安装或端口未监听，再调用本机加速器探测回退。
- **扩展端自动同步**：`background.js` 在安装/启动时调用 `chrome.runtime.sendNativeMessage("com.netpen.bridge", {cmd:"getStatus"})`，把上游写入 `chrome.storage.local.bridgeProxy` 并缓存 `bridgeInfo`。优先级为 本地桥接 > 桌面端管理策略 > 本地手动配置；首次安装若从未保存开关状态且桥接返回有效上游，则自动启用并应用 PAC；之后用户手动开关的选择保持不变。
- **弹窗显示**：打开弹窗时实时查询本地桥接，显示“已连接 NetPen 本地软件：SOCKS5 127.0.0.1:7902（服务运行中）”，代理地址只读；桥接可用但无上游时显示警告并保持手动可编辑；桥接不可用时退回管理策略或手动填写。
- **权限变化**：扩展新增 `nativeMessaging` 权限，从 1.1.2 升级到 1.1.3 时浏览器可能要求重新确认一次权限；文件内容、扩展 ID 与旧存储保持不变。

## 1.3.2 相对 1.3.1 的改动

### 浏览器扩展不再写死 7897 端口

- **默认安全**：扩展 1.1.2 首次安装默认 `enabled: false`，`proxyString` 默认为空；不会在安装或自动注册后立即用 `SOCKS5 127.0.0.1:7897` 接管浏览器代理。旧版 1.1.1 升级时若本地从未显式保存开启状态，会自动回到未启用并清除扩展设置的 PAC，浏览器恢复系统代理。
- **空端口禁止启用**：弹窗中未填写有效代理地址时，打开开关会被阻止并提示“请先填写本机加速器的代理地址再启用”；后台在配置无效时也会清除自身 PAC，不再保留会把网页导向死端口的旧配置。
- **桌面端自动同步上游**：桌面端注册/更新浏览器扩展，以及安装/更新服务时，会读取服务当前 `--socks5` 上游，写入 HKCU 管理策略 `Software\Policies\Microsoft\Edge\3rdparty\extensions\<扩展ID>\policy`（Chrome 为 `Software\Policies\Google\Chrome\...`）的 `proxyString` 值（形如 `SOCKS5 127.0.0.1:7902`）。扩展通过 `manifest` 的 `storage.managed_schema` 读取 `chrome.storage.managed.proxyString`，优先于本地存储，并在策略变化时重新应用 PAC；关闭“自动注册浏览器扩展”时清理该策略。
- **弹窗显示同步来源**：由桌面端管理的代理地址在弹窗中只读，并显示“已由 NetPen 桌面端自动同步：SOCKS5 ...”；手动加载扩展（未安装服务/未开启自动注册）时，在弹窗中填写本机加速器实际 SOCKS5 端口后即可启用。
- **固定扩展公钥**：`manifest.json` 增加原签名密钥对应的 `key`，解压到任意目录或手动加载解压缩扩展时都保持扩展 ID `bnnemjegabibklaplmmojmahbaaegpdj`，策略与旧存储不会失联。

### 浏览器扩展内置站点规则（1.1.1 新增，1.1.2 保留）

- 61 条常用站点规则作为内置数据保存在 `extension\common.js` 的 `BUILTIN_RULES` 中：60 条走代理（ChatGPT/OpenAI、Instagram/Facebook/Meta、WhatsApp、Microsoft/Office/OneDrive、Copilot、YouTube 工作室等），1 条 `127.0.0.1 → direct`。
- 首次安装扩展（`onInstalled` 的 `install`，或升级/启动时规则字段缺失）会自动把这 61 条写入 `chrome.storage.local.rules` 并立即生成 PAC；不是远程下发，离线安装也能生效。
- 升级扩展不会覆盖用户已有规则，也不会重复写入；用户之后手动删除到空列表（`rules: []`）会被视为明确选择并保留，不会再次自动恢复。内置规则可在弹窗中正常置顶、删除或修改。
- 内置规则只是安装时的初始数据；扩展的 `defaults.rules` 也返回这组内置规则，因此首次安装瞬间弹窗未等待存储写入时也不会显示空白。

## 1.3.1 相对 1.3 的改动

### 后端与共享校验

- **IOCP 数据面**：拆出 `backend\relay\src\IocpPump.h`，每方向单 16 KB 缓冲、半关闭、完成包计数与 shutdown 清理；修复 `IocpMaybeShutdownSendLocked` 声明顺序和释放后访问锁的问题。回环测试覆盖 4 MiB 双向、64 会话、32 次异常断开和关闭回收。
- **统一规则校验**：新增 `shared\RuleSyntax.h`、`RuleFile.h`、`Options.h`、`Validation.h`、`PipeClient.h`；桌面、网页、后端共用同一套规则解析。端口严格校验（`1080abc` 不再误读为 1080），启动参数严格校验（98 项检查），规则保存加入并发冲突保护。修正 `@domain` 等合法 `@` 指令被网页编辑器拦截的问题。
- **运行时健壮性**：后端新增 `--check-rules` 只检查不启动；后端改用 Unicode API 支持中文路径/程序名；长进程名统计与 JSON 转义修复；审计日志按序轮转；规则重载失败保留旧规则；进程 PID 复用按进程出生时间校验。
- **桌面与网页**：规则分组统计不再漏 `@` 域名策略；拖拽换组保留注释与 `@` 指令；窗口最小高度与设置页布局适配 96/120/144/192 四档 DPI，最后一行不再压状态栏；EXE 资源版本统一为 `1.3.1`。
- **扩展自动注册**：`ExtensionPreference` 仅在注册表显式保存 `AutoInstallExtension=1` 时开启（首次默认关闭，已保存选择继续保留）；界面文案为“自动注册浏览器扩展（Edge / Chrome）”。此前保存过 `1` 的机器升级后仍自动注册。
- **非管理员读检查**：修复非管理员启动时对已存在 `ExtensionInstallAllowlist` 的只读检查，不再误报或尝试写入。

### 桌面端 ask 弹窗确认（本版补齐）

规则文件中 `@domain` 或 `@default` 命中 `ask` 时，Relay 不再只是空等超时，而是向桌面端请求一次性确认：

- Relay 作为客户端连接命名管道 `\\.\pipe\NetPenPrompt`，发送单行 UTF-8 请求：`ASK <exe> <pid> <host> <rule> <timeoutSec>`，字段中的控制字符会被替换；桌面端返回 `ALLOW`、`DENY` 或 `TIMEOUT`。
- 桌面端管道 ACL 仅允许 `SYSTEM`、`Administrators` 和当前登录用户，使用 `FILE_FLAG_FIRST_PIPE_INSTANCE | PIPE_REJECT_REMOTE_CLIENTS`；Relay 端通过 `GetNamedPipeServerProcessId` 校验服务端 EXE 路径必须为同目录 `NetPenApp.exe`，桌面端通过 `GetNamedPipeClientProcessId` 校验客户端必须为同目录 `NetPenRelay.exe`，防止同名管道被本地其它进程伪造。
- 弹窗显示程序名/PID、目标域名、匹配规则和剩余秒数；默认按钮为“否”，使用带超时的系统确认框（`MessageBoxTimeoutW`，缺失时退回普通确认框）。只有明确点击“是”才放行；超时、关闭、忽略、桌面未启动、服务停止、端点校验失败或应答格式异常一律拒绝（fail-closed）。
- 服务停止会立即唤醒正在等待确认的请求并拒绝；等待期间只阻塞对应连接线程，不影响其它连接。审计结果分别记录 `ask-denied`（用户拒绝）与 `ask-timeout`（超时/不可用），日志记录等待确认与放行结果。
- 全新桌面/Relay 需位于同一目录并使用同版本；如果只升级桌面端而未把服务路径切到 1.3.1，旧目录 Relay 与桌面端路径不一致，`ask` 会安全拒绝，重装服务后恢复。

### 1.3 已有的用户态能力（继续保留）

- **进程树会话**：`--rules` 模式下子进程未单独命中规则时沿父进程链继承最近的祖先规则，会话根 PID/映像/完整路径进入决策和审计。
- **域名策略**：`@default`、`@ask-timeout`、`@template`、`@domain` 指令；支持 `allow / deny / ask / direct`；内置 `codex / claude / cursor` 域名模板，显式 `@domain` 优先。
- **增量域名嗅探**：ClientHello 支持跨 TLS record、跨 TCP 分段重组 SNI；HTTP Host 支持跨分段；裸 IP / ECH 按 `@default` 处理。
- **审计**：`--audit-file` 输出 JSONL（时间、会话、PID、映像、域名、端口、决策、规则、结果、上下行字节、时长），按 `--audit-max-mb` / `--audit-keep` 轮转。
- **direct 绕过 TUN**：`direct` 直连 socket 绑定物理网卡（`IP_UNICAST_IF` / `IPV6_UNICAST_IF`），无物理网卡或绑定失败时 fail-closed；`--no-direct-bind` 可关闭。
- **桌面增强**：多加速器适配（含 1.3 已完成的端口/进程适配）、开机自启动、浏览器扩展自动注册、内置规则示例与帮助、自动检测/自愈与安装服务时附加 `--audit-file`。

### 域名策略示例

```text
# 只让 Codex 会话访问其常用域名，其余域名/裸 IP 默认拒绝
codex.exe proxy 1080
@template codex.exe codex
@default deny
@ask-timeout 10
@domain * *.example.com ask
```

`ask` 示例会弹出桌面确认框；不运行桌面端时请求会在 10 秒内自动拒绝并记录 `ask-timeout`。

## 构建

需要 Windows x64、VS 2022 或 2026 BuildTools 的 MSVC x64 工具链、Windows SDK 10.0.26100.0 与 PowerShell。源码包已带 `third_party\WinDivert`（2.2.2-A）。`build.cmd` 会自动查找 `vswhere` 并调用 `vcvars64.bat`，也可以在 VS x64 开发者命令提示符中运行。

```powershell
.\build.cmd app          # 只编译 NetPenApp.exe（需先存在 bin\app.res，或直接跑完整构建）
.\build.cmd web          # 编译 NetPenUI.exe
.\build.cmd relay        # 编译 NetPenRelay.exe 并复制 WinDivert.dll
.\build.cmd              # 依次编译桌面、网页、Relay
.\build.cmd test ask_tests.cpp     # 运行单个原生测试
.\bin\NetPenRelay.exe --selftest-policy
.\bin\NetPenApp.exe --preview
```

代码未签名。运行时 Relay 可与 `WinDivert.dll` 同目录，发布包已经放好。

## 升级与回退

1. 退出旧桌面端；用管理员 PowerShell 进入 `outputs\NetPen-1.3.4\scripts` 运行 `.\install-service.ps1`（或直接运行桌面端“安装/更新服务”），把服务 `ImagePath` 指向 `outputs\NetPen-1.3.4\NetPenRelay.exe`，再启动 `start-app.cmd`。保持“自动注册浏览器扩展（Edge / Chrome）”开启并重启桌面端一次，会保留扩展 1.1.3 与 `com.netpen.bridge` 本地桥接；彻底关闭并重启浏览器后生效。
2. 回退到上一版：重新运行 `outputs\NetPen-1.3.3\scripts\install-service.ps1` 并用 `outputs\NetPen-1.3.3\start-app.cmd` 启动。
3. 回退到更早版本：使用 `outputs\NetPen-1.3.2`、`outputs\NetPen-1.3.1`、`outputs\NetPen-1.3` 或 `outputs\NetPen-1.2-unoptimized` 目录/对应 ZIP。

## 固定文件 SHA-256（本次构建）

| 文件 | SHA-256 |
| --- | --- |
| NetPenApp.exe | `a58700a53d844913e02822e6a6b02c96adee9cac36ded6f7a9a7357ec3be826b` |
| NetPenUI.exe | `0cb7fe981c4744b4cb73ae268aa550823a99743c3295f10e247d93da0d5dbfda` |
| NetPenRelay.exe | `98d0c0ceffa0787315f46ec25fc926d2c58ec70af184a5d72e54447024e97286` |
| extension/NetPen-SiteSplit.crx | `ef5ae90796078e959efa535f6192ef9fba940d29950bacdfe16d2b1e7820f3b7` |

## 复测

需要 Python 3.10+、PowerShell、Node.js、Playwright 的 Node 模块与 Microsoft Edge。

```powershell
$env:NODE_PATH="$env:TEMP\netpen-pw\node_modules"   # 若 Playwright 安装在临时目录
python -B -u run_checks.py --skip-build --stress 10
```

加 `--release "解压后的发布目录"` 可使用发布目录中的 EXE、扩展与脚本复测；加 `--no-browser` 跳过 Edge 用例。默认测试只使用回环地址、临时目录和临时浏览器配置，不安装服务、不加载驱动、不修改系统代理。详细覆盖与未验证边界见 `TESTS.md`。