# NetPen 1.3.4 · 验证与边界记录

本地构建 · Windows x64 · 2026-12-18

## 验证结果

全套隔离回归命令：`python -B -u run_checks.py --skip-build --stress 10`，全部 31 个检查步骤退出码 0；`results\summary.json` 中 `completed=true`，文件哈希与本节一致。详细输出见 `results\full_run_1.3.4.txt` 与 `results\*.txt`。另用打包后的发布目录执行 `python -B -u run_checks.py --release <发布目录> --skip-build --stress 2`，23 个步骤全部退出码 0，记录见 `results\full_run_1.3.4_release.txt`；干净分享包目录同样 23 个步骤全部通过，记录见 `results\full_run_1.3.4_share.txt`。测试只使用回环地址、临时目录和临时浏览器配置，不启动真实服务、不加载驱动、不注册服务、不修改系统代理。

本地桥接另外做了两项端到端验证：
- 直接按 Chrome 原生消息协议启动 `bin\NetPenApp.exe chrome-extension://bnnemjegabibklaplmmojmahbaaegpdj/`，返回 `{"ok":true,"appVersion":"1.3.4","socks5":"127.0.0.1:7897","proxyString":"SOCKS5 127.0.0.1:7897","listening":true,"serviceState":"Running"}`。
- 临时写入 `HKCU\Software\Microsoft\Edge\NativeMessagingHosts\com.netpen.bridge`（验证后立即删除）启动隔离 Edge 配置加载扩展 1.1.3：扩展自动连接本地 NetPenApp，保存 `bridgeProxy=SOCKS5 127.0.0.1:7897`、`bridgeInfo.connected=true`，首次安装自动启用并生成包含该上游的 PAC，`level_of_control=controlled_by_this_extension`。

| 检查 | 结果 | 覆盖重点 |
| --- | --- | --- |
| 构建 | 通过 | `build.cmd` 编译 NetPenApp.exe、NetPenUI.exe、NetPenRelay.exe，版本资源 1.3.4 |
| native-desktop | 32/32 | 桌面规则/日志/核心逻辑、保存并发、拼音与分组辅助 |
| native-save | 25/25 | 规则读写、`@` 指令接受/拒绝、保存冲突、指令不进入分组统计 |
| native-group | 27/27 | 分组视图、拖拽保留注释与 `@` 指令、`@domain` 统计 |
| native-accel | 27/27 | 多加速器端口/进程适配、检测与新增的「选择加速器 ▼」菜单选项（9 个适配项、端口状态标签、端口合法） |
| native-autostart | 6/6 | 开机自启动注册/取消与路径校验 |
| native-ask | 10/10 | 桌面 ask 管道：ALLOW/DENY/TIMEOUT、畸形请求、超时越界、伪造客户端路径拒绝、UTF-8、服务重启 |
| native-relay | 25/25 | 控制管道互斥、重载失败保留旧规则、Unicode 路径/日志、IOCP 回环基础、ask 客户端 6 项（请求字段、ALLOW/DENY、畸形应答、伪造服务端路径、无端点快速拒绝、停止唤醒） |
| loopback-02 ~ 10 | 各 25/25 | 重复 10 轮 relay 回环：4 MiB 双向、64 会话、32 次异常断开、关闭回收、ask 客户端用例 |
| relay-policy | 36/36 | `--selftest-policy`：旧规则兼容、非法指令/端口/域名拒绝、模板、进程树、SNI/HTTP 嗅探、审计 JSONL |
| relay-rules | 40/40 | `--check-rules` 离线规则检查（不启动 Relay、不打开驱动） |
| cli-options | 98/98 | 启动参数严格校验与边界拒绝 |
| native-window-96/120/144/192 | 各 41/41 | 四档 DPI 窗口布局、最小高度、设置页不压状态栏、清理退出 |
| web-api | 68/68 | 离线本地接口、规则校验/保存冲突、日志与统计 |
| launcher-paths | 18 项通过 | 启动/安装脚本路径解析，无任何注册表/服务/驱动动作 |
| installer-input | 61 项通过 | `install-service.ps1` 参数与规则指令预检，不安装服务 |
| ext-rules | 11/11 | 扩展规则匹配/规范化、内置 61 条规则完整性与顺序、默认安全未启用/空代理拒绝、首次安装写入、升级保留已有/空规则、managed proxyString 优先与失效回退、native bridge 自动同步/首次自动启用/显式开关保留/断开回退 |
| web-mock | 8 项通过 | 网页离线模拟，无脚本错误、不调用真实接口 |
| web-browser | 3 项通过 | 编译后的 NetPenUI 与 Edge 临时配置：加载、日志、禁用重载、非法输入、保存与重开 |
| ext-popup | 1 项通过 | 浏览器扩展弹窗模拟（4 组规则含置顶/添加/删除/停用/错误提示；managed 与 native 自动同步只读显示、无上游警告） |
| ext-profile | 6 项通过 | 隔离 Edge 配置加载扩展 1.1.3（固定 ID）：首次安装自带 61 条规则但默认未启用、空代理禁止开启、手动填 SOCKS5 127.0.0.1:7902 后启用并应用 PAC、新增域名后 62 条持久化、停用保留规则 |

本次构建 EXE 的 SHA-256：

| 文件 | SHA-256 |
| --- | --- |
| NetPenApp.exe | `a58700a53d844913e02822e6a6b02c96adee9cac36ded6f7a9a7357ec3be826b` |
| NetPenUI.exe | `0cb7fe981c4744b4cb73ae268aa550823a99743c3295f10e247d93da0d5dbfda` |
| NetPenRelay.exe | `98d0c0ceffa0787315f46ec25fc926d2c58ec70af184a5d72e54447024e97286` |
| extension/NetPen-SiteSplit.crx | `ef5ae90796078e959efa535f6192ef9fba940d29950bacdfe16d2b1e7820f3b7` |

## 1.3.4 主要改动

- 桌面端“服务设置 → 上游代理”右上角新增「选择加速器 ▼」菜单：首项为“自动检测（使用本机已运行的加速器）”，其后按自动检测顺序列出自由猫、Tyty、v2rayN、Clash Verge、Clash for Windows、Mihomo Party、FlClash、NekoRay、Shadowsocks 共 9 项；标签显示读取到的本地端口与“运行中 / 未运行”，菜单顶部显示当前上游。
- 选择具体加速器后自动填入 `127.0.0.1:<端口>`、锁定手动选择并在状态栏提示点击「安装 / 更新服务」生效；选择“自动检测”立即重新探测本机可用加速器。
- `native-tests\accel_tests.cpp` 新增 4 项选择器检查（总计 27/27 通过）；`preview.ps1` 在 96/144 DPI 各 41 项检查通过，设置页预览可见新按钮且不遮挡标题。
- 产品版本升至 1.3.4，三份 EXE 重新编译；扩展保持 1.1.3，本地桥接与上游同步逻辑未改动。
- 开源许可：项目采用 Apache License 2.0，新增 `LICENSE`、`NOTICE`、`THIRD_PARTY_NOTICES.md`；发布包与分享包附带 `licenses/WinDivert-LICENSE.txt`，WinDivert 继续按其 LGPLv3 / GPLv2 双许可分发。
- 边界：为避免覆盖正在运行的旧桌面端（窗口类互斥），未在自动化中对真实弹出菜单做鼠标点击测试；选择器逻辑由单元测试与预览布局验证覆盖。

## 1.3.3 主要修复

- 新增 Chrome/Edge 原生消息主机 `com.netpen.bridge`：桌面端注册/更新扩展时生成 `%LOCALAPPDATA%\NetPen\bridge\com.netpen.bridge.json` 并写入 HKCU NativeMessagingHosts（Edge/Chrome）；关闭自动注册时清理。
- `NetPenApp.exe` 支持原生消息模式：收到扩展来源参数时读取长度前缀 JSON 并返回当前上游 SOCKS5、端口监听、服务状态、应用版本；不弹窗、不申请管理员。上游优先取服务 `--socks5`，否则回退本机加速器探测。
- 扩展 1.1.3 新增 `nativeMessaging` 权限，后台启动/安装与弹窗打开时自动连接本地软件；上游优先级：本地桥接 > 桌面端管理策略 > 本地手动配置；首次运行且无显式开关偏好时，若获得有效上游则自动启用并应用 PAC。
- 弹窗新增本地连接状态展示（如“已连接 NetPen 本地软件：SOCKS5 127.0.0.1:7902（服务运行中）”）以及无上游警告；本地同步时代理地址只读。
- 产品版本升至 1.3.3，三份 EXE 重新编译；扩展升至 1.1.3 并重新打包 CRX（同一签名密钥与扩展 ID）。

## 1.3.2 主要修复

- 针对其他电脑上出现的 `ERR_PROXY_CONNECTION_FAILED`：扩展 1.1.2 首次安装默认 `enabled: false`、`proxyString` 为空，不再用写死的 `SOCKS5 127.0.0.1:7897` 接管浏览器代理；代理为空时弹窗阻止开启，后台遇到无效配置清除自身 PAC 而不是保留旧配置。
- 扩展 `manifest.json` 增加固定公钥 `key` 与 `storage.managed_schema`；弹窗显示“已由 NetPen 桌面端自动同步”，同步字段只读。
- 桌面端 `WriteExtensionProxyPolicy` 在注册/更新扩展与安装/更新服务时，把当前服务上游写入 Edge/Chrome 的 `3rdparty.extensions.<id>.policy` 的 `proxyString`（`SOCKS5 host:port`），切换上游自动更新；关闭自动注册时清理策略。
- 产品版本升至 1.3.2，三份 EXE 重新编译；扩展升至 1.1.2 并重新打包 CRX（同一签名密钥与扩展 ID）。
- 扩展隔离测试新增空代理阻止、手动 SOCKS5 端口启用、managed 代理显示与回退用例；规则单测增至 10 项。

## 1.3.1 / 1.1.1 的主要修复

- IOCP 数据面拆出 `IocpPump.h`，修复发送锁清理声明顺序与释放后访问锁，回环并发/断开/关闭用例通过。
- 桌面、网页、Relay 共用 `shared\RuleSyntax.h`、`RuleFile.h`、`Options.h`、`Validation.h`、`PipeClient.h`；端口和启动参数严格校验；规则保存并发冲突只允许一个成功；网页允许合法 `@domain` 指令。
- 后端支持 Unicode 路径/程序名、`--check-rules`、长名称统计与 JSON 转义、审计日志有序轮转、重载失败保留旧规则、PID 出生时间校验。
- 桌面/网页修复分组统计漏 `@` 策略、拖拽换组丢注释/指令、最小高度与设置页布局；资源版本统一到 1.3.1。
- 桌面端新增 ask 确认管道服务端（`\\.\pipe\NetPenPrompt`，ACL 限 SYSTEM/Administrators/当前用户，首实例独占、拒绝远程），校验客户端为同目录 `NetPenRelay.exe`，弹出带超时的默认“否”确认框；Relay 端校验服务端为同目录 `NetPenApp.exe`，仅接受 `ALLOW` 放行，超时/不可用/异常/停止全部拒绝。
- 浏览器扩展自动注册改为显式选择开启（`AutoInstallExtension=1` 才开启），已有保存选择保留；文案更新为“自动注册浏览器扩展（Edge / Chrome）”。
- 浏览器扩展升级到 1.1.1（同一扩展 ID 与签名密钥），把 61 条常用站点规则作为内置数据写入 `common.js`，首次安装自动写入存储并应用 PAC；升级保留已有或用户清空后的规则列表，不重复写入。

## 边界与未验证项

- **驱动未重编/未加载**：发布运行时继续使用原驱动二进制与默认 `--rules` 用户态模式；`backend\driver` 中的 WFP 重定向、内核进程树、UDP 53 重定向源码未参与本版构建、未签名、未实测；`--wfp-redirect` 仅做了离线边界检查，不代表驱动已可用。
- **未做真实 TUN / 物理网卡绑定实测**：`direct` 的 `IP_UNICAST_IF` / `IPV6_UNICAST_IF` 代码已接入并有失败即拒绝保护，但回归未启动真实 TUN 加速器验证端到端分流效果。
- **ask 弹窗未由自动测试点击真实系统对话框**：自动化在隔离命名管道上用测试钩子覆盖桌面端 10 项与 Relay 端 6 项协议/安全/停止唤醒；`MessageBoxTimeoutW` 的实际显示、默认按钮与超时关闭由同一接口调用，需在有交互桌面会话时人工确认一次视觉效果。
- **未做管理员级服务安装/实际代理流量回归**：`install-service.ps1` 只做了 61 项预检（不执行安装）；默认回归不启停真实服务、不读系统代理。升级后需将服务重新指向最新版本的 `NetPenRelay.exe`，桌面端与 Relay 同目录才能完成 ask 确认握手。
- **HKCU 浏览器策略写入未在管理员会话实测**：当前测试会话为标准用户，不能写入 `HKCU\Software\Policies`；扩展侧 `chrome.storage.managed` 的优先/回退逻辑由单测与弹窗模拟验证。本地桥接（NativeMessagingHosts 位于普通 HKCU 路径）已完成真实 Edge 端到端验证，可作为不依赖管理策略的主路径。
- **旧版浏览器扩展的现场已断网状态需手动恢复**：若其他电脑已安装 1.1.1 并启用了错误端口，升级 1.1.3 后在 Edge 重启或重新加载扩展后扩展会优先连接本地桥接并自动采用正确上游；若桥接不可用且曾显式保存错误 `enabled=true`，请在弹窗中修改代理端口或关闭开关。
- **扩展 1.1.3 权限变更**：新增 `nativeMessaging` 权限，浏览器升级时可能提示重新确认；旧版扩展存储与规则保留。
- 桌面端、网页端与 Relay 均无代码签名；审计日志可能包含进程名与访问域名，请留意日志文件权限与分享范围。
- 1.3、1.3.1、1.3.2 与未优化 1.2-unoptimized 等历史版本均已保留未删除。