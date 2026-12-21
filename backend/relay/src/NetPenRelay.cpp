// NetPenRelay.cpp — NetPen 用户态包级转发器（路线 2 的第三段）。
//
// 组成：
//  1) 两个 WinDivert NETWORK 层句柄（不同优先级，保证注入能被下一级句柄看到）：
//       out  (priority 100)：outbound & !loopback & (tcp or UDP，但排除 DHCP/DHCPv6 端口)
//       loop (priority   0)：loopback & tcp
//  2) 对 out 句柄收到的 TCP 包做策略判定：
//       - 先用 GetExtendedTcpTable 按五元组拿 PID，再 IOCTL_LOOKUP_PROCESS(pid) 问驱动；
//         之所以不能只靠 LOOKUP_FLOW：ALE_FLOW_ESTABLISHED 要等三次握手完成才写流表，
//         而 SYN 已经在路上，建连首包查流表必然未命中。
//       - 拿不到 PID 时退回 IOCTL_LOOKUP_FLOW（覆盖 relay 启动前已建立的流）。
//       - Direct → 原样回注；Block → 丢弃；
//       - Proxy → DNAT 到本机地址:rule.proxyPort（本地 relay 监听端口），记录映射。
//  3) loop 句柄：本机 relay 监听 socket 发回的包（src 端口 == relayPort）按映射
//     把源地址/端口改回原始远端，回给发起端；其余回环流量一律原样放行。
//  4) 每个出现过的 proxyPort 懒启动一个监听线程（AF_INET6 双栈）：
//     accept → 查映射得到原始目的 → 连上游 SOCKS5 → SOCKS5 CONNECT → 双向中继。
//  5) UDP：只做泄漏防护——命中 Proxy/Block 策略的进程的 UDP 包直接丢弃（不做转发）。
//     例外：DHCP/DHCPv6（UDP 67/68/546/547）是链路协商报文，不进抓包队列、不参与策略判断。
//     否则网卡拿不到 IPv4 租约（停在 169.254.x、没有默认网关），Windows 不会弹认证页。
//
// 需要管理员权限（\\.\NetPen 的 SDDL 限制 + WinDivert 驱动加载）。
// 纯用户态策略表模式（不依赖 NetPen 驱动，规则写在本地文件里）：
//   --rules rules.txt    每行: "<exe名或完整路径>" (proxy <port> | block | direct)
//   按进程映像名/完整路径匹配（先到先得，都不命中 = direct）；Proxy 进程的 UDP 一律丢弃。
// 自测模式（不依赖驱动，仅用于端到端验证包改写/回环改写/SOCKS5 中继链路）：
//   --test-proxy-exe curl.exe --test-proxy-dst 80 --test-proxy-listen 1080
//   把指定进程发往指定目的端口的 TCP 一律视为 Proxy 规则，proxyPort 取 --test-proxy-listen。
// 用法：NetPenRelay.exe [--socks5 host:port] [--verbose] [--run-seconds N] [--rules FILE]
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <stdio.h>
#include <string>
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include <mutex>
#include <thread>
#include <atomic>
#include <algorithm>
#include <fstream>
#include <sstream>
#include <cctype>
#include <ctime>
#include <set>
#include <winsvc.h>
#include <sddl.h>
#include <mstcpip.h>
#include <ipifcons.h>
#include <tlhelp32.h>

#include "../../../shared/Options.h"
#include "windivert.h"
#include "NetPenIoctl.h"

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "iphlpapi.lib")

// ---------------------------------------------------------------------------
// 全局状态
// ---------------------------------------------------------------------------
static HANDLE g_dev = INVALID_HANDLE_VALUE;
static HANDLE g_handleOut = INVALID_HANDLE_VALUE;
static HANDLE g_handleLoop = INVALID_HANDLE_VALUE;
static HANDLE g_stopEvent = NULL;

static std::string g_socksHost = "127.0.0.1";
static UINT16 g_socksPort = 1080;
static bool g_verbose = false;
static UINT g_runSeconds = 0;   // 0 = 一直运行；>0 用于冒烟自测：到点自行优雅退出
static std::atomic<bool> g_running(true);

static std::atomic<unsigned long long> g_statOut(0), g_statDirect(0), g_statProxy(0),
    g_statBlock(0), g_statLoopRewrite(0), g_statRelayConns(0), g_statUdpDrop(0),
    g_statListenFail(0), g_statDomainDenied(0), g_statDomainAsk(0), g_statDirectTun(0);

// 自测钩子（仅 --test-* 给出时生效；生产模式不使用）
static std::string g_testExe;       // 小写 exe 名：视为 Proxy
static UINT16 g_testDstPort = 0;    // 触发 Proxy 的目的端口
static UINT16 g_testListenPort = 0; // 本地 relay 监听端口（proxyPort）
static std::string g_testBlockExe;  // 小写 exe 名：视为 Block（丢弃）
static UINT16 g_testBlockDstPort = 0;

// 纯用户态策略表（--rules FILE；生产可用，不需要 NetPen 驱动）
struct Rule {
    bool fullPath = false;             // true: 按完整路径匹配；false: 只按 exe 文件名匹配
    std::string match;                 // 已转小写
    UINT32 action = 0;                 // NetPenActionDirect / Block / Proxy
    UINT16 proxyPort = 0;              // Proxy 时的本地 relay 监听端口
};
static std::vector<Rule> g_rules;
static bool g_rulesMode = false;
static std::string g_rulesPath;

// 域名策略（写在 rules.txt 里，以 @ 开头，不改变旧版 <exe> proxy|block|direct 规则）：
//   @default allow|deny|ask|direct      未命中域名规则的默认动作（默认 allow，兼容旧行为）
//   @ask-timeout SEC                     ask 等待秒数（1-60，默认 10；到期默认拒绝）
//   @template codex|claude|cursor <exe>  给指定会话根/进程加载常用域名白名单
//   @domain <exe|*> <pattern> allow|deny|ask|direct   按域名匹配，先到先得；pattern 支持 *.example.com
enum DomainAction {
    DomainAllow = 0,
    DomainDeny = 1,
    DomainAsk = 2,
    DomainDirect = 3,
};

struct DomainRule {
    std::string app;        // 小写 exe 名、完整路径或 "*"
    bool anyApp = false;
    bool fullPath = false;
    std::string pattern;    // 小写域名或 *.domain
    int action = DomainAllow;
    bool fromTemplate = false;
    std::string label;      // 审计里展示的来源（@domain / @template:codex）
};

struct DomainPolicyConfig {
    bool enabled = false;           // 出现任意 @ 指令即为 true
    int defaultAction = DomainAllow;
    int askTimeoutSec = 10;
    std::vector<DomainRule> rules;
};

static DomainPolicyConfig g_domainPolicy;

// 审计日志（JSONL，按大小轮转）
static std::string g_auditFile;
static unsigned long long g_auditMaxBytes = 10ull * 1024 * 1024;
static int g_auditKeep = 3;
static std::mutex g_auditMu;

// 直连绕过 TUN：绑定物理网卡接口索引（0 = 未找到/关闭）
static std::atomic<UINT32> g_physicalIfIndex(0);
static std::atomic<bool> g_physicalIfResolved(false);

// 进程树（用户态 --rules 模式的父子继承与 session 根）
struct ProcNode {
    DWORD ppid = 0;
    std::string exe;          // 小写 basename
    ULONGLONG createTime = 0;
    ULONGLONG lastSeen = 0;
};
static std::mutex g_treeMu;
static std::unordered_map<DWORD, ProcNode> g_procNodes;

// 上游 SOCKS5 认证（RFC 1929 用户名/密码；两者任一非空即启用）
static std::string g_socksUser;
static std::string g_socksPass;

// 运行期选项
static std::string g_statsFile;   // 每 5 秒写一次按进程统计（JSON）
static std::string g_logFile;     // --service 时把 stdout 重定向到这里（追加）
static bool g_ctlPipe = false;    // 控制管道 \\.\pipe\NetPenRelayCtl（托盘使用）
static bool g_serviceMode = false;

// 客户端在线门闩（fail-closed）：--require-client 或 --service 时启用。
// NetPenApp 每 2 秒通过控制管道发 alive 心跳；超过 kClientAliveTimeoutMs 没心跳（客户端没开/被杀/崩溃）
// 就把命中 proxy 规则的进程改为 Block（断网），避免客户端没开时这些进程绕过隔离直连出去。
// direct / block / 未命中规则的进程不受影响；客户端来过（或恢复心跳）后自动回到正常代理。
static bool g_requireClient = false;
static const unsigned long long kClientAliveTimeoutMs = 12000;
static std::atomic<unsigned long long> g_clientLastSeenMs(0);   // 0 = 从未见过客户端
static std::atomic<bool> g_clientAlive(false);
static std::atomic<unsigned long long> g_clientStateChangeMs(0); // 状态翻转时间戳，用于作废决策缓存

// 按进程统计（key = 小写 exe 文件名；取不到时用 "(unknown)"）
struct ProcStat {
    unsigned long long tcpPkts = 0, proxiedPkts = 0, blockedPkts = 0, udpDropped = 0;
    unsigned long long conns = 0, activeConns = 0, bytesUp = 0, bytesDown = 0;
};
static std::unordered_map<std::string, ProcStat> g_procStats;

static const wchar_t* kCtlPipeName = L"\\\\.\\pipe\\NetPenRelayCtl";
// ask 桌面确认管道（NetPenApp 为服务端）；测试可替换这些变量。
static std::wstring g_askPipeName = L"\\\\.\\pipe\\NetPenPrompt";
static std::wstring g_askServerExePath;   // 空 = NetPenRelay 同目录的 NetPenApp.exe

// WFP 重定向模式（--wfp-redirect）：
// 驱动把受保护进程的 TCP 重定向到 127.0.0.1:wfpTcpPort，把 UDP 53 重定向到 127.0.0.1:wfpDnsPort。
// relay 不再打开 WinDivert；策略由 relay 启动/热加载时通过 NETPEN_IOCTL_SET_POLICY 下发给驱动。
static bool g_wfpRedirect = false;
static UINT16 g_wfpTcpPort = 10800;
static UINT16 g_wfpDnsPort = 5353;
static std::string g_dnsUpstreamHost = "1.1.1.1";
static UINT16 g_dnsUpstreamPort = 53;
static SOCKET g_dnsSock = INVALID_SOCKET;
static std::atomic<unsigned long long> g_statDnsQueries(0), g_statDnsAllowed(0),
    g_statDnsDenied(0), g_statDnsDirect(0), g_statDnsFailed(0);

#ifndef SO_ORIGINAL_DST
#define SO_ORIGINAL_DST 0x300F
#endif

// ---------------------------------------------------------------------------
// 键与表
// ---------------------------------------------------------------------------
struct FlowKey {
    UINT8 isV6 = 0;
    UINT16 localPort = 0;    // 主机字节序
    UINT16 remotePort = 0;   // 主机字节序
    UINT32 localAddr[4] = { 0, 0, 0, 0 };
    UINT32 remoteAddr[4] = { 0, 0, 0, 0 };
    bool operator==(const FlowKey& o) const {
        return isV6 == o.isV6 && localPort == o.localPort && remotePort == o.remotePort &&
               memcmp(localAddr, o.localAddr, 16) == 0 && memcmp(remoteAddr, o.remoteAddr, 16) == 0;
    }
};
struct FlowKeyHash {
    size_t operator()(const FlowKey& k) const {
        size_t h = (size_t)k.localPort * 1315423911u + k.remotePort + k.isV6;
        for (int i = 0; i < 4; ++i) {
            h ^= (size_t)k.localAddr[i] + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
            h ^= (size_t)k.remoteAddr[i] + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
        }
        return h;
    }
};

struct ClientKey {
    UINT8 isV6 = 0;
    UINT16 port = 0;
    UINT32 addr[4] = { 0, 0, 0, 0 };
    bool operator==(const ClientKey& o) const {
        return isV6 == o.isV6 && port == o.port && memcmp(addr, o.addr, 16) == 0;
    }
};
struct ClientKeyHash {
    size_t operator()(const ClientKey& k) const {
        size_t h = (size_t)k.port * 2654435761u + k.isV6;
        for (int i = 0; i < 4; ++i) h ^= (size_t)k.addr[i] + 0x9e3779b97f4a7c15ull + (h << 6) + (h >> 2);
        return h;
    }
};

struct FlowDecision {
    UINT32 action = 0;
    UINT16 proxyPort = 0;
    UINT32 pid = 0;
    UINT32 sessionRoot = 0;
    std::string sessionExe;
    std::string sessionFull;
    ULONGLONG ts = 0;
    std::string exe;        // 进程映像名（小写，仅用于统计/展示；未知为空）
};

struct Redirect {
    UINT8 isV6 = 0;
    UINT16 relayPort = 0;   // 本地 relay 监听端口（主机序）
    UINT16 origPort = 0;    // 原始目的端口（主机序）
    UINT32 origAddr[4] = { 0, 0, 0, 0 };
    UINT32 pid = 0;
    UINT32 sessionRoot = 0;
    std::string sessionExe;
    std::string sessionFull;
    ULONGLONG ts = 0;
    std::string exe;        // 发起该连接的进程映像名（供按进程统计）
};

static std::mutex g_mu;
static unsigned long long g_decisionEpoch = 0; // protected by g_mu
static std::unordered_map<FlowKey, FlowDecision, FlowKeyHash> g_decisions;   // 五元组 → 策略（带 TTL）
static std::unordered_map<ClientKey, Redirect, ClientKeyHash> g_redirects;  // 客户端端点 → 原始目的
static std::unordered_set<UINT16> g_listeningPorts;

static ULONGLONG NowMs() { return GetTickCount64(); }

// 打点：which 0=tcpPkts 1=proxiedPkts 2=blockedPkts 3=udpDropped
static void StatsBump(const std::string& exe, int which)
{
    std::lock_guard<std::mutex> lk(g_mu);
    ProcStat& ps = g_procStats[exe.empty() ? std::string("(unknown)") : exe];
    switch (which) {
    case 0: ps.tcpPkts++; break;
    case 1: ps.proxiedPkts++; break;
    case 2: ps.blockedPkts++; break;
    case 3: ps.udpDropped++; break;
    default: break;
    }
}

static void Log(const char* fmt, ...)
{
    if (!g_verbose) return;
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    printf("\n");
}

// ---------------------------------------------------------------------------
// 驱动查询（\\.\NetPen）
// ---------------------------------------------------------------------------
static bool QueryDriverProcess(UINT32 pid, NETPEN_PROCESS_INFO* info)
{
    if (g_dev == INVALID_HANDLE_VALUE) return false;
    NETPEN_PROCESS_QUERY q;
    memset(&q, 0, sizeof(q));
    q.pid = pid;
    DWORD bytes = 0;
    return DeviceIoControl(g_dev, NETPEN_IOCTL_LOOKUP_PROCESS, &q, sizeof(q),
                           info, sizeof(*info), &bytes, NULL) != FALSE;
}

static bool QueryDriverFlow(const FlowKey& k, UINT8 protocol, NETPEN_FLOW_INFO* info)
{
    if (g_dev == INVALID_HANDLE_VALUE) return false;
    NETPEN_LOOKUP_REQUEST req;
    memset(&req, 0, sizeof(req));
    req.key.isV6 = k.isV6;
    req.key.protocol = protocol;
    req.key.localPort = k.localPort;
    req.key.remotePort = k.remotePort;
    memcpy(req.key.localAddr, k.localAddr, 16);
    memcpy(req.key.remoteAddr, k.remoteAddr, 16);
    DWORD bytes = 0;
    return DeviceIoControl(g_dev, NETPEN_IOCTL_LOOKUP_FLOW, &req, sizeof(req),
                           info, sizeof(*info), &bytes, NULL) != FALSE;
}

// ---------------------------------------------------------------------------
// 按五元组查 PID（当前连接表）
// ---------------------------------------------------------------------------
static UINT32 FindPidForTcp(const FlowKey& k)
{
    DWORD size = 0;
    if (!k.isV6) {
        DWORD rc = GetExtendedTcpTable(NULL, &size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_ALL, 0);
        if (rc != ERROR_INSUFFICIENT_BUFFER) return 0;
        std::vector<BYTE> buf(size);
        rc = GetExtendedTcpTable(buf.data(), &size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_ALL, 0);
        if (rc != NO_ERROR) return 0;
        MIB_TCPTABLE_OWNER_PID* t = (MIB_TCPTABLE_OWNER_PID*)buf.data();
        for (DWORD i = 0; i < t->dwNumEntries; ++i) {
            const MIB_TCPROW_OWNER_PID& r = t->table[i];
            if (r.dwLocalAddr == k.localAddr[0] &&
                ntohs((u_short)r.dwLocalPort) == k.localPort &&
                r.dwRemoteAddr == k.remoteAddr[0] &&
                ntohs((u_short)r.dwRemotePort) == k.remotePort)
                return r.dwOwningPid;
        }
    } else {
        DWORD rc = GetExtendedTcpTable(NULL, &size, FALSE, AF_INET6, TCP_TABLE_OWNER_PID_ALL, 0);
        if (rc != ERROR_INSUFFICIENT_BUFFER) return 0;
        std::vector<BYTE> buf(size);
        rc = GetExtendedTcpTable(buf.data(), &size, FALSE, AF_INET6, TCP_TABLE_OWNER_PID_ALL, 0);
        if (rc != NO_ERROR) return 0;
        MIB_TCP6TABLE_OWNER_PID* t = (MIB_TCP6TABLE_OWNER_PID*)buf.data();
        for (DWORD i = 0; i < t->dwNumEntries; ++i) {
            const MIB_TCP6ROW_OWNER_PID& r = t->table[i];
            if (memcmp(r.ucLocalAddr, k.localAddr, 16) == 0 &&
                ntohs((u_short)r.dwLocalPort) == k.localPort &&
                memcmp(r.ucRemoteAddr, k.remoteAddr, 16) == 0 &&
                ntohs((u_short)r.dwRemotePort) == k.remotePort)
                return r.dwOwningPid;
        }
    }
    return 0;
}

static UINT32 FindPidForUdp(UINT8 isV6, const UINT32 addr[4], UINT16 localPort)
{
    DWORD size = 0;
    if (!isV6) {
        DWORD rc = GetExtendedUdpTable(NULL, &size, FALSE, AF_INET, UDP_TABLE_OWNER_PID, 0);
        if (rc != ERROR_INSUFFICIENT_BUFFER) return 0;
        std::vector<BYTE> buf(size);
        rc = GetExtendedUdpTable(buf.data(), &size, FALSE, AF_INET, UDP_TABLE_OWNER_PID, 0);
        if (rc != NO_ERROR) return 0;
        MIB_UDPTABLE_OWNER_PID* t = (MIB_UDPTABLE_OWNER_PID*)buf.data();
        for (DWORD i = 0; i < t->dwNumEntries; ++i) {
            const MIB_UDPROW_OWNER_PID& r = t->table[i];
            if (r.dwLocalAddr == addr[0] && ntohs((u_short)r.dwLocalPort) == localPort)
                return r.dwOwningPid;
        }
    } else {
        DWORD rc = GetExtendedUdpTable(NULL, &size, FALSE, AF_INET6, UDP_TABLE_OWNER_PID, 0);
        if (rc != ERROR_INSUFFICIENT_BUFFER) return 0;
        std::vector<BYTE> buf(size);
        rc = GetExtendedUdpTable(buf.data(), &size, FALSE, AF_INET6, UDP_TABLE_OWNER_PID, 0);
        if (rc != NO_ERROR) return 0;
        MIB_UDP6TABLE_OWNER_PID* t = (MIB_UDP6TABLE_OWNER_PID*)buf.data();
        for (DWORD i = 0; i < t->dwNumEntries; ++i) {
            const MIB_UDP6ROW_OWNER_PID& r = t->table[i];
            if (memcmp(r.ucLocalAddr, addr, 16) == 0 && ntohs((u_short)r.dwLocalPort) == localPort)
                return r.dwOwningPid;
        }
    }
    return 0;
}

// WFP 把连接重定向到 127.0.0.1:relayPort 后，accept 看到的对端端点就是原进程
// 发起连接时使用的本地端点。按本地端口（+ 地址优先）反查 TCP 表，跳过 relay 自己，
// 就能拿到原始进程 PID。旧包级模式不依赖这个路径。
static UINT32 FindPidByTcpLocalEndpoint(UINT8 isV6, const UINT32 addr[4], UINT16 localPort)
{
    DWORD self = GetCurrentProcessId();
    UINT32 fallback = 0;
    DWORD size = 0;
    if (!isV6) {
        DWORD rc = GetExtendedTcpTable(NULL, &size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_ALL, 0);
        if (rc != ERROR_INSUFFICIENT_BUFFER) return 0;
        std::vector<BYTE> buf(size);
        rc = GetExtendedTcpTable(buf.data(), &size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_ALL, 0);
        if (rc != NO_ERROR) return 0;
        MIB_TCPTABLE_OWNER_PID* t = (MIB_TCPTABLE_OWNER_PID*)buf.data();
        for (DWORD i = 0; i < t->dwNumEntries; ++i) {
            const MIB_TCPROW_OWNER_PID& r = t->table[i];
            if (r.dwOwningPid == 0 || r.dwOwningPid == 4 || r.dwOwningPid == self) continue;
            if (ntohs((u_short)r.dwLocalPort) != localPort) continue;
            if (r.dwLocalAddr == addr[0]) return r.dwOwningPid;
            if (!fallback) fallback = r.dwOwningPid;
        }
    } else {
        DWORD rc = GetExtendedTcpTable(NULL, &size, FALSE, AF_INET6, TCP_TABLE_OWNER_PID_ALL, 0);
        if (rc != ERROR_INSUFFICIENT_BUFFER) return 0;
        std::vector<BYTE> buf(size);
        rc = GetExtendedTcpTable(buf.data(), &size, FALSE, AF_INET6, TCP_TABLE_OWNER_PID_ALL, 0);
        if (rc != NO_ERROR) return 0;
        MIB_TCP6TABLE_OWNER_PID* t = (MIB_TCP6TABLE_OWNER_PID*)buf.data();
        for (DWORD i = 0; i < t->dwNumEntries; ++i) {
            const MIB_TCP6ROW_OWNER_PID& r = t->table[i];
            if (r.dwOwningPid == 0 || r.dwOwningPid == 4 || r.dwOwningPid == self) continue;
            if (ntohs((u_short)r.dwLocalPort) != localPort) continue;
            if (memcmp(r.ucLocalAddr, addr, 16) == 0) return r.dwOwningPid;
            if (!fallback) fallback = r.dwOwningPid;
        }
    }
    return fallback;
}

static UINT32 FindPidByUdpLocalEndpoint(const sockaddr_storage& from)
{
    UINT32 a[4] = { 0, 0, 0, 0 };
    UINT8 isV6 = 0;
    UINT16 port = 0;
    if (from.ss_family == AF_INET) {
        const sockaddr_in* s4 = (const sockaddr_in*)&from;
        a[0] = s4->sin_addr.s_addr;
        port = ntohs(s4->sin_port);
        isV6 = 0;
    } else if (from.ss_family == AF_INET6) {
        const sockaddr_in6* s6 = (const sockaddr_in6*)&from;
        if (IN6_IS_ADDR_V4MAPPED(&s6->sin6_addr)) {
            memcpy(&a[0], (const UINT8*)&s6->sin6_addr + 12, 4);
            isV6 = 0;
        } else {
            memcpy(a, &s6->sin6_addr, 16);
            isV6 = 1;
        }
        port = ntohs(s6->sin6_port);
    }
    UINT32 pid = FindPidForUdp(isV6, a, port);
    if (pid && pid != (UINT32)GetCurrentProcessId()) return pid;
    // 回退：仅按本地端口匹配 IPv4/IPv6 UDP 表，跳过 relay 自身
    DWORD self = GetCurrentProcessId();
    DWORD size = 0;
    DWORD rc = GetExtendedUdpTable(NULL, &size, FALSE, AF_INET, UDP_TABLE_OWNER_PID, 0);
    if (rc == ERROR_INSUFFICIENT_BUFFER) {
        std::vector<BYTE> buf(size);
        if (GetExtendedUdpTable(buf.data(), &size, FALSE, AF_INET, UDP_TABLE_OWNER_PID, 0) == NO_ERROR) {
            MIB_UDPTABLE_OWNER_PID* t = (MIB_UDPTABLE_OWNER_PID*)buf.data();
            for (DWORD i = 0; i < t->dwNumEntries; ++i) {
                const MIB_UDPROW_OWNER_PID& r = t->table[i];
                if (ntohs((u_short)r.dwLocalPort) == port && r.dwOwningPid != 0 &&
                    r.dwOwningPid != 4 && r.dwOwningPid != self) return r.dwOwningPid;
            }
        }
    }
    size = 0;
    rc = GetExtendedUdpTable(NULL, &size, FALSE, AF_INET6, UDP_TABLE_OWNER_PID, 0);
    if (rc == ERROR_INSUFFICIENT_BUFFER) {
        std::vector<BYTE> buf(size);
        if (GetExtendedUdpTable(buf.data(), &size, FALSE, AF_INET6, UDP_TABLE_OWNER_PID, 0) == NO_ERROR) {
            MIB_UDP6TABLE_OWNER_PID* t = (MIB_UDP6TABLE_OWNER_PID*)buf.data();
            for (DWORD i = 0; i < t->dwNumEntries; ++i) {
                const MIB_UDP6ROW_OWNER_PID& r = t->table[i];
                if (ntohs((u_short)r.dwLocalPort) == port && r.dwOwningPid != 0 &&
                    r.dwOwningPid != 4 && r.dwOwningPid != self) return r.dwOwningPid;
            }
        }
    }
    return 0;
}

// 查询 WFP 重定向连接的原始目的地址（Windows SO_ORIGINAL_DST）。
static bool GetOriginalDestination(SOCKET c, UINT8* isV6, UINT32 origAddr[4], UINT16* origPort)
{
    SOCKADDR_STORAGE ss;
    int len = sizeof(ss);
    memset(&ss, 0, sizeof(ss));
    int r = getsockopt(c, IPPROTO_IPV6, SO_ORIGINAL_DST, (char*)&ss, &len);
    if (r != 0 || (ss.ss_family != AF_INET && ss.ss_family != AF_INET6)) {
        len = sizeof(ss);
        memset(&ss, 0, sizeof(ss));
        r = getsockopt(c, IPPROTO_IP, SO_ORIGINAL_DST, (char*)&ss, &len);
    }
    if (r != 0) return false;
    memset(origAddr, 0, 16);
    if (ss.ss_family == AF_INET) {
        sockaddr_in* s4 = (sockaddr_in*)&ss;
        if (s4->sin_addr.s_addr == 0 || s4->sin_port == 0) return false;
        *isV6 = 0;
        origAddr[0] = s4->sin_addr.s_addr;
        *origPort = ntohs(s4->sin_port);
        return true;
    }
    if (ss.ss_family == AF_INET6) {
        sockaddr_in6* s6 = (sockaddr_in6*)&ss;
        if (s6->sin6_port == 0) return false;
        if (IN6_IS_ADDR_V4MAPPED(&s6->sin6_addr)) {
            *isV6 = 0;
            memcpy(&origAddr[0], (const UINT8*)&s6->sin6_addr + 12, 4);
        } else {
            *isV6 = 1;
            memcpy(origAddr, &s6->sin6_addr, 16);
        }
        *origPort = ntohs(s6->sin6_port);
        return true;
    }
    return false;
}

// ---------------------------------------------------------------------------
// 策略判定（带 30 秒缓存）
// ---------------------------------------------------------------------------
static std::string WideToUtf8(const wchar_t* w)
{
    if (!w || !*w) return {};
    int count = (int)wcslen(w);
    int n = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, w, count, NULL, 0, NULL, NULL);
    if (n <= 0) return {};
    std::string s((size_t)n, '\0');
    if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, w, count, s.data(), n, NULL, NULL)) return {};
    return s;
}

static std::wstring Utf8Path(const std::string& s)
{
    if (s.empty() || s.size() > INT_MAX) return {};
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), (int)s.size(), NULL, 0);
    if (n <= 0) return {};
    std::wstring w(n, 0);
    if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), (int)s.size(), w.data(), n)) return {};
    return w;
}

// Rules, logs and browser JSON use UTF-8 regardless of the system ANSI code page.
static bool GetProcessImagePathLower(UINT32 pid, std::string* outLower, ULONGLONG* born = nullptr)
{
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return false;
    if (born) {
        FILETIME start{}, end{}, kernel{}, user{};
        if (GetProcessTimes(h, &start, &end, &kernel, &user))
            *born = (ULONGLONG(start.dwHighDateTime) << 32) | start.dwLowDateTime;
    }
    wchar_t path[1024]{};
    DWORD size = _countof(path);
    BOOL ok = QueryFullProcessImageNameW(h, 0, path, &size);
    std::vector<wchar_t> longPath;
    if (!ok && GetLastError() == ERROR_INSUFFICIENT_BUFFER) {
        longPath.resize(32768);
        size = (DWORD)longPath.size();
        ok = QueryFullProcessImageNameW(h, 0, longPath.data(), &size);
    }
    CloseHandle(h);
    if (!ok) return false;
    *outLower = np_rules::MatchKey(WideToUtf8(longPath.empty() ? path : longPath.data()));
    return !outLower->empty();
}

static std::string BaseNameOf(const std::string& fullLower)
{
    size_t pos = fullLower.find_last_of("\\/");
    return (pos == std::string::npos) ? fullLower : fullLower.substr(pos + 1);
}

// 进程映像名（小写 exe 文件名）；取不到返回空串。
static std::string ExeNameOfPid(UINT32 pid)
{
    std::string full;
    if (pid == 0 || !GetProcessImagePathLower(pid, &full)) return std::string();
    return BaseNameOf(full);
}

static std::string LowerCopy(std::string s)
{
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return (char)tolower(c); });
    return s;
}

static const char* DomainActionName(int action)
{
    switch (action) {
    case DomainAllow: return "allow";
    case DomainDeny: return "deny";
    case DomainAsk: return "ask";
    case DomainDirect: return "direct";
    default: return "allow";
    }
}

static int ParseDomainAction(const std::string& raw)
{
    std::string s = LowerCopy(raw);
    if (s == "allow") return DomainAllow;
    if (s == "deny") return DomainDeny;
    if (s == "ask") return DomainAsk;
    if (s == "direct") return DomainDirect;
    return -1;
}

struct BuiltinTemplate {
    std::string name;
    std::vector<std::string> patterns;
};

static const std::vector<BuiltinTemplate>& BuiltinTemplates()
{
    static const std::vector<BuiltinTemplate> t = {
        { "codex", {
            "openai.com", "*.openai.com", "chatgpt.com", "*.chatgpt.com",
            "*.oaistatic.com", "*.oaiusercontent.com", "github.com", "*.github.com",
            "*.githubusercontent.com", "registry.npmjs.org", "*.npmjs.org",
            "pypi.org", "*.pypi.org", "*.pythonhosted.org" } },
        { "claude", {
            "anthropic.com", "*.anthropic.com", "claude.ai", "*.claude.ai",
            "*.claudeusercontent.com", "github.com", "*.github.com",
            "*.githubusercontent.com", "registry.npmjs.org", "*.npmjs.org",
            "pypi.org", "*.pypi.org" } },
        { "cursor", {
            "cursor.com", "*.cursor.com", "cursor.sh", "*.cursor.sh",
            "*.cursorapi.com", "openai.com", "*.openai.com",
            "github.com", "*.github.com", "*.githubusercontent.com",
            "marketplace.visualstudio.com", "*.visualstudio.com", "*.npmjs.org" } },
    };
    return t;
}

static bool AddDomainRule(const std::string& appRaw, const std::string& patternRaw, int action,
                          const std::string& label, bool fromTemplate, DomainPolicyConfig* cfg)
{
    std::string app = LowerCopy(appRaw);
    if (app.empty()) return false;
    std::string pattern;
    if (!np_rules::Pattern(patternRaw, &pattern)) return false;
    DomainRule r;
    r.anyApp = (app == "*");
    r.fullPath = (app.find('\\') != std::string::npos || app.find('/') != std::string::npos);
    r.app = app;
    r.pattern = pattern;
    r.action = action;
    r.fromTemplate = fromTemplate;
    r.label = label;
    cfg->rules.push_back(r);
    return true;
}

static std::string RuleActionName(UINT32 action)
{
    return action == NetPenActionProxy ? "proxy" :
           (action == NetPenActionBlock ? "block" : "direct");
}

static bool ParseRulesContent(const std::string& content, const std::string& displayPath,
                              std::vector<Rule>* outRules, DomainPolicyConfig* outPolicy)
{
    // Build a candidate privately and publish only after the final line validates.
    DomainPolicyConfig cfg;
    std::vector<Rule> parsed;
    std::string error;
    bool ok = np_rules::Parse(content, &error, [&](np_rules::Entry e) {
        using np_rules::Kind;
        if (e.kind == Kind::Process) {
            Rule r;
            r.fullPath = e.app.find('\\') != std::string::npos;
            r.match = std::move(e.app);
            r.action = e.action == "proxy" ? NetPenActionProxy :
                       (e.action == "block" ? NetPenActionBlock : NetPenActionDirect);
            r.proxyPort = (UINT16)e.number;
            parsed.push_back(std::move(r));
            return true;
        }
        cfg.enabled = true;
        if (e.kind == Kind::DefaultAction) cfg.defaultAction = ParseDomainAction(e.action);
        else if (e.kind == Kind::Timeout) cfg.askTimeoutSec = (int)e.number;
        else if (e.kind == Kind::Domain) {
            std::string label = "@domain " + e.app + " " + e.argument + " " + e.action;
            return AddDomainRule(e.app, e.argument, ParseDomainAction(e.action), label, false, &cfg);
        } else if (e.kind == Kind::Template) {
            for (const auto& tmpl : BuiltinTemplates()) {
                if (tmpl.name != e.argument) continue;
                for (const auto& pattern : tmpl.patterns) {
                    auto label = "@template:" + tmpl.name + " " + e.app + " " + pattern + " allow";
                    if (!AddDomainRule(e.app, pattern, DomainAllow, label, true, &cfg)) return false;
                }
                return true;
            }
            return false;
        }
        return true;
    });
    if (!ok) {
        printf("[rules] %s\n", error.c_str());
        return false;
    }
    outRules->swap(parsed);
    const size_t activeRules = outRules->size();
    printf("[rules] 已加载 %u 条进程规则、%u 条域名规则（%s）：\n",
           (unsigned)activeRules, (unsigned)cfg.rules.size(), displayPath.c_str());
    for (size_t i = 0; i < outRules->size(); ++i) {
        const Rule& r = (*outRules)[i];
        if (r.action == NetPenActionProxy)
            printf("  %u) %s%s -> proxy %u\n", (unsigned)(i + 1), r.fullPath ? "[path] " : "",
                   r.match.c_str(), (unsigned)r.proxyPort);
        else
            printf("  %u) %s%s -> %s\n", (unsigned)(i + 1), r.fullPath ? "[path] " : "",
                   r.match.c_str(), RuleActionName(r.action).c_str());
    }
    if (cfg.enabled) {
        printf("[policy] 域名策略已启用：默认=%s，ask 超时=%d 秒，域名规则=%u 条\n",
               DomainActionName(cfg.defaultAction), cfg.askTimeoutSec, (unsigned)cfg.rules.size());
        for (size_t i = 0; i < cfg.rules.size(); ++i) {
            printf("  %u) %s\n", (unsigned)(i + 1), cfg.rules[i].label.c_str());
        }
    }
    *outPolicy = std::move(cfg);
    fflush(stdout);
    return true;
}

static bool LoadRules(const std::string& path, std::vector<Rule>* outRules, DomainPolicyConfig* outPolicy)
{
    HANDLE file = CreateFileW(Utf8Path(path).c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE,
                              NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) {
        printf("[rules] 无法打开规则文件: %s (Win32 %lu)\n", path.c_str(), GetLastError());
        return false;
    }
    std::string data;
    char chunk[16384];
    DWORD n;
    BOOL ok;
    while ((ok = ReadFile(file, chunk, sizeof(chunk), &n, NULL)) && n)
        data.append(chunk,n);
    CloseHandle(file);
    if (!ok) {
        printf("[rules] 读取规则文件失败，未应用不完整内容。\n");
        return false;
    }
    return ParseRulesContent(data, path, outRules, outPolicy);
}

// ---------------------------------------------------------------------------
// 用户态进程树（--rules 模式）：自进程起向父进程回溯，先匹配到规则者生效。
// 子进程继承父进程规则（原按 exe 单独匹配无法覆盖 node → python → curl 链）。
// ---------------------------------------------------------------------------
// Windows can reuse a PID while a child still has the old parent PID.
// Compare creation times in 100 ns FILETIME units, without rounding to ms.
static bool ParentIsOlder(ULONGLONG child, ULONGLONG parent)
{
    return !parent || !child || parent <= child;
}

static std::atomic<ULONGLONG> g_treeUpdatedMs(0);

static void RefreshProcessTree(DWORD required = 0)
{
    // A burst of new connections should not produce concurrent process snapshots.
    static std::mutex refresh;
    std::lock_guard<std::mutex> serial(refresh);
    const auto last = g_treeUpdatedMs.load();
    if (last && NowMs() - last < 100) {
        std::lock_guard<std::mutex> lk(g_treeMu);
        if (!required || g_procNodes.count(required)) return;
    }
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    std::unordered_map<DWORD, std::pair<DWORD, std::string> > current;
    PROCESSENTRY32W pe;
    memset(&pe, 0, sizeof(pe));
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            current[pe.th32ProcessID] = std::make_pair(pe.th32ParentProcessID,
                                                    np_rules::MatchKey(WideToUtf8(pe.szExeFile)));
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    if (current.empty()) return;
    ULONGLONG now = NowMs();
    std::lock_guard<std::mutex> lk(g_treeMu);
    for (auto it = current.begin(); it != current.end(); ++it) {
        ProcNode& n = g_procNodes[it->first];
        if (n.ppid != it->second.first || n.exe != it->second.second) n.createTime = 0;
        n.ppid = it->second.first;
        n.exe = std::move(it->second.second);
        n.lastSeen = now;
    }
    for (auto it = g_procNodes.begin(); it != g_procNodes.end();) {
        if (now - it->second.lastSeen > 180000ull) it = g_procNodes.erase(it);
        else ++it;
    }
    g_treeUpdatedMs = now;
}

struct ChainNode {
    UINT32 pid = 0;
    std::string full;
    std::string base;
};

static bool BuildProcessChain(UINT32 pid, std::vector<ChainNode>* chain)
{
    chain->clear();
    if (pid == 0) return false;
    bool missing = false;
    {
        std::lock_guard<std::mutex> lk(g_treeMu);
        missing = (g_procNodes.find(pid) == g_procNodes.end());
    }
    if (missing || NowMs() - g_treeUpdatedMs.load() > 1000) RefreshProcessTree(pid);
    std::set<DWORD> seen;
    DWORD cur = pid;
    ULONGLONG child = 0;
    while (cur != 0 && seen.size() < 64 && seen.insert(cur).second) {
        std::string full;
        ULONGLONG born = 0;
        bool gotFull = GetProcessImagePathLower(cur, &full, &born);
        DWORD ppid = 0;
        std::string base;
        {
            std::lock_guard<std::mutex> lk(g_treeMu);
            auto it = g_procNodes.find(cur);
            if (it != g_procNodes.end()) {
                ProcNode& cached = it->second;
                // A live replacement must not inherit an obsolete cached parent.
                const bool reused = (born && cached.createTime && born != cached.createTime) ||
                    (gotFull && !cached.exe.empty() && cached.exe != BaseNameOf(full));
                if (!reused) {
                    ppid = cached.ppid;
                    base = cached.exe;
                    if (born) cached.createTime = born;
                    else born = cached.createTime;
                } else {
                    cached.createTime = 0;
                    g_treeUpdatedMs = 0;
                }
            }
        }
        if (!ParentIsOlder(child, born)) break;
        if (born) child = born;
        if (gotFull) base = BaseNameOf(full);
        if (base.empty() && !gotFull) break;
        ChainNode n;
        n.pid = cur;
        n.full = gotFull ? full : std::string();
        n.base = base;
        chain->push_back(n);
        if (ppid == 0) break;
        cur = ppid;
    }
    return !chain->empty();
}

// 从 self 向根回溯，返回第一个命中显式规则的节点（self 优先，其次父/祖父）。
static bool MatchRuleInChain(const std::vector<Rule>& rules, const std::vector<ChainNode>& chain,
                             Rule* out, size_t* matchedIdx)
{
    for (size_t i = 0; i < chain.size(); ++i) {
        const ChainNode& n = chain[i];
        for (size_t j = 0; j < rules.size(); ++j) {
            const Rule& r = rules[j];
            bool hit = r.fullPath ? (!n.full.empty() && n.full == r.match) : (n.base == r.match);
            if (hit) {
                if (out) *out = r;
                if (matchedIdx) *matchedIdx = i;
                return true;
            }
        }
    }
    return false;
}

// 按进程树匹配 pid；sessionRoot=命中的规则根进程，子进程继承其规则与域名策略。
static bool MatchRuleByPid(UINT32 pid, Rule* out, UINT32* sessionRoot, std::string* sessionExe,
                           std::string* sessionFull)
{
    if (pid == 0) return false;
    std::vector<ChainNode> chain;
    if (!BuildProcessChain(pid, &chain)) return false;
    Rule r;
    size_t idx = 0;
    bool ok = false;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        ok = MatchRuleInChain(g_rules, chain, &r, &idx);
    }
    if (!ok) return false;
    if (out) *out = r;
    if (sessionRoot) *sessionRoot = chain[idx].pid;
    if (sessionExe) *sessionExe = chain[idx].base;
    if (sessionFull) *sessionFull = chain[idx].full;
    return true;
}

static bool DomainPatternMatches(const std::string& pattern, const std::string& host)
{
    if (host.empty()) return false;
    if (pattern == "*") return true;
    if (pattern.size() > 2 && pattern[0] == '*' && pattern[1] == '.') {
        const std::string suffix = pattern.substr(1);   // ".example.com"
        return host.size() > suffix.size() &&
               host.compare(host.size() - suffix.size(), suffix.size(), suffix) == 0;
    }
    return host == pattern;
}

static bool DomainAppMatches(const DomainRule& r, const std::string& full, const std::string& base)
{
    if (r.anyApp) return true;
    if (r.fullPath) return !full.empty() && full == r.app;
    return base == r.app;
}

struct DomainDecision {
    int action = DomainAllow;
    std::string rule;
    std::string reason;
};

static std::string NormalizeHost(std::string host)
{
    host = LowerCopy(host);
    while (!host.empty() && host.back() == '.') host.pop_back();
    if (!host.empty() && host.front() == '[') {
        size_t rb = host.find(']');
        if (rb != std::string::npos) host = host.substr(1, rb - 1);
    }
    return host;
}

static DomainDecision DecideDomainWithPolicy(const DomainPolicyConfig& cfg,
                                             const std::string& rootFull, const std::string& rootBase,
                                             const std::string& selfFull, const std::string& selfBase,
                                             const std::string& rawHost)
{
    DomainDecision d;
    std::string host = NormalizeHost(rawHost);
    if (!cfg.enabled) {
        d.action = DomainAllow;
        d.rule = "legacy";
        return d;
    }
    // A catch-all domain is still a domain rule. Unidentified connections
    // and literal IPs must follow @default, including @default deny.
    IN_ADDR v4{};
    IN6_ADDR v6{};
    if (host.empty() || host.find_first_of(" \t\r\n") != std::string::npos || host.find('\0') != host.npos ||
        InetPtonA(AF_INET, host.c_str(), &v4) == 1 ||
        InetPtonA(AF_INET6, host.c_str(), &v6) == 1) {
        d.action = cfg.defaultAction;
        d.rule = "default";
        d.reason = "no-host";
        return d;
    }
    // 显式 @domain 规则优先于内置 @template 白名单（用户显式 deny/ask 可覆盖模板）。
    for (int pass = 0; pass < 2; ++pass) {
        bool wantTemplate = (pass == 1);
        for (size_t i = 0; i < cfg.rules.size(); ++i) {
            const DomainRule& r = cfg.rules[i];
            if (r.fromTemplate != wantTemplate) continue;
            bool appOk = r.anyApp || (DomainAppMatches(r, rootFull, rootBase) && !rootBase.empty());
            if (!appOk) appOk = DomainAppMatches(r, selfFull, selfBase) && !selfBase.empty();
            if (!appOk) continue;
            if (!DomainPatternMatches(r.pattern, host)) continue;
            d.action = r.action;
            d.rule = r.label;
            return d;
        }
    }
    d.action = cfg.defaultAction;
    d.rule = "default";
    return d;
}

// ---------------------------------------------------------------------------
// 审计 JSONL
// ---------------------------------------------------------------------------
static std::string JsonEscape(const std::string& s)
{
    std::string out;
    out.reserve(s.size() + 8);
    for (size_t i = 0; i < s.size(); ++i) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\b': out += "\\b"; break;
        case '\f': out += "\\f"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) {
                char b[8];
                sprintf_s(b, "\\u%04x", (unsigned)c);
                out += b;
            } else {
                out += (char)c;
            }
            break;
        }
    }
    return out;
}

static void FormatIsoTime(ULONGLONG epochMs, std::string* iso)
{
    time_t secs = (time_t)(epochMs / 1000ull);
    unsigned ms = (unsigned)(epochMs % 1000ull);
    struct tm tmv;
    gmtime_s(&tmv, &secs);
    char b[64];
    sprintf_s(b, "%04d-%02d-%02dT%02d:%02d:%02d.%03uZ",
              tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday,
              tmv.tm_hour, tmv.tm_min, tmv.tm_sec, ms);
    *iso = b;
}

static std::string BuildAuditLine(const Redirect& rd, const std::string& host,
                                  const std::string& decision, const std::string& rule,
                                  const std::string& outcome, UINT64 upBytes, UINT64 downBytes,
                                  ULONGLONG durationMs, ULONGLONG epochMs)
{
    std::string iso;
    FormatIsoTime(epochMs, &iso);
    std::ostringstream os;
    os << "{\"ts\":\"" << iso << "\",\"ts_ms\":" << epochMs
       << ",\"session\":\"" << (rd.sessionRoot ? rd.sessionRoot : rd.pid) << "\""
       << ",\"session_exe\":\"" << JsonEscape(rd.sessionExe) << "\""
       << ",\"pid\":" << rd.pid
       << ",\"image\":\"" << JsonEscape(rd.exe) << "\""
       << ",\"host\":\"" << JsonEscape(NormalizeHost(host)) << "\""
       << ",\"port\":" << (unsigned)rd.origPort
       << ",\"decision\":\"" << JsonEscape(decision) << "\""
       << ",\"rule\":\"" << JsonEscape(rule) << "\""
       << ",\"outcome\":\"" << JsonEscape(outcome) << "\""
       << ",\"upBytes\":" << upBytes
       << ",\"downBytes\":" << downBytes
       << ",\"durationMs\":" << durationMs << "}";
    return os.str();
}

static void RotateAuditLocked()
{
    if (g_auditKeep < 1) g_auditKeep = 1;
    for (int i = g_auditKeep; i >= 1; --i) {
        std::string dst = g_auditFile + "." + std::to_string(i);
        std::string src = (i == 1) ? g_auditFile : (g_auditFile + "." + std::to_string(i - 1));
        if (!MoveFileExW(Utf8Path(src).c_str(), Utf8Path(dst).c_str(), MOVEFILE_REPLACE_EXISTING) &&
            GetLastError() != ERROR_FILE_NOT_FOUND) break;
    }
}

static void AppendAuditLine(const std::string& line)
{
    if (g_auditFile.empty()) return;
    std::lock_guard<std::mutex> lk(g_auditMu);
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (GetFileAttributesExW(Utf8Path(g_auditFile).c_str(), GetFileExInfoStandard, &d)) {
        ULONGLONG sz = ((ULONGLONG)d.nFileSizeHigh << 32) | d.nFileSizeLow;
        if (g_auditMaxBytes > 0 && sz + line.size() + 1 > g_auditMaxBytes) RotateAuditLocked();
    }
    FILE* f = NULL;
    if (_wfopen_s(&f, Utf8Path(g_auditFile).c_str(), L"ab") == 0 && f) {
        fwrite(line.data(), 1, line.size(), f);
        fputc('\n', f);
        fclose(f);
    }
}

static void WriteAudit(const Redirect& rd, const std::string& host, const std::string& decision,
                       const std::string& rule, const std::string& outcome,
                       UINT64 upBytes, UINT64 downBytes, ULONGLONG durationMs)
{
    if (g_auditFile.empty()) return;
    ULONGLONG nowMs = NowMs();
    SYSTEMTIME st;
    GetSystemTime(&st);
    FILETIME ft;
    SystemTimeToFileTime(&st, &ft);
    ULARGE_INTEGER li;
    li.LowPart = ft.dwLowDateTime;
    li.HighPart = ft.dwHighDateTime;
    ULONGLONG epochMs = (li.QuadPart - 116444736000000000ull) / 10000ull;
    AppendAuditLine(BuildAuditLine(rd, host, decision, rule, outcome, upBytes, downBytes, durationMs, epochMs));
    (void)nowMs;
}

static std::string AskField(const std::string& s, size_t maxLen)
{
    std::string r;
    for (unsigned char c : s) {
        if (r.size() >= maxLen) break;
        if (c < 0x20 || c == 0x7f) c = ' ';
        r.push_back((char)c);
    }
    return r;
}

static std::wstring ExpectedAskServerPath()
{
    if (!g_askServerExePath.empty()) return g_askServerExePath;
    wchar_t mod[1024] = L"";
    DWORD n = GetModuleFileNameW(NULL, mod, 1024);
    if (n == 0 || n >= 1024) return L"";
    std::wstring exe(mod);
    size_t slash = exe.find_last_of(L"\\/");
    if (slash == std::wstring::npos) return L"";
    return exe.substr(0, slash) + L"\\NetPenApp.exe";
}

// Authenticate the confirmation endpoint by executable path, not just by pipe name.
// The pipe ACL already limits connections, but any local process could pre-create a
// squatted pipe with the same name; only the sibling NetPenApp.exe may answer.
static bool AskServerTrusted(HANDLE pipe)
{
    DWORD pid = 0;
    if (!GetNamedPipeServerProcessId(pipe, &pid) || pid == 0) return false;
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!proc) return false;
    wchar_t path[1024] = L"";
    DWORD n = 1024;
    bool ok = QueryFullProcessImageNameW(proc, 0, path, &n) != FALSE;
    CloseHandle(proc);
    if (!ok) return false;
    std::wstring expected = ExpectedAskServerPath();
    return !expected.empty() && _wcsicmp(path, expected.c_str()) == 0;
}

static bool AskPipeIo(HANDLE pipe, bool isWrite, void* buf, DWORD len, DWORD* done,
                      ULONGLONG deadline)
{
    *done = 0;
    OVERLAPPED op{};
    op.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!op.hEvent) return false;
    DWORD n = 0;
    BOOL ok = isWrite ? WriteFile(pipe, buf, len, &n, &op)
                      : ReadFile(pipe, buf, len, &n, &op);
    if (!ok) {
        DWORD e = GetLastError();
        if (e != ERROR_IO_PENDING) { CloseHandle(op.hEvent); return false; }
        for (;;) {
            ULONGLONG now = GetTickCount64();
            if (now >= deadline) { CancelIoEx(pipe, &op); CloseHandle(op.hEvent); return false; }
            DWORD slice = (DWORD)(std::min<ULONGLONG>)(deadline - now, 100);
            HANDLE waits[2];
            DWORD count = 0;
            if (g_stopEvent) waits[count++] = g_stopEvent;
            DWORD evIndex = count;
            waits[count++] = op.hEvent;
            DWORD w = WaitForMultipleObjects(count, waits, FALSE, slice);
            if (w == WAIT_OBJECT_0 && evIndex == 1) {
                CancelIoEx(pipe, &op);
                CloseHandle(op.hEvent);
                return false;
            }
            if (w == WAIT_OBJECT_0 + evIndex) break;
            if (w == WAIT_TIMEOUT) continue;
            CancelIoEx(pipe, &op);
            CloseHandle(op.hEvent);
            return false;
        }
        if (!GetOverlappedResult(pipe, &op, &n, FALSE)) {
            CloseHandle(op.hEvent);
            return false;
        }
    }
    CloseHandle(op.hEvent);
    *done = n;
    return true;
}

// Ask the desktop control window for an explicit one-shot decision.
// Return 1 = user allowed, 0 = user denied, -1 = timeout / unavailable / error (fail closed).
// A response is accepted only after verifying the named-pipe server is the sibling
// NetPenApp.exe; anything else is ignored and treated as denial.
static int PromptDesktopAsk(const Redirect& rd, const std::string& host,
                            const std::string& rule, int timeoutSec)
{
    timeoutSec = (std::clamp)(timeoutSec, 1, 60);
    ULONGLONG deadline = GetTickCount64() + (ULONGLONG)timeoutSec * 1000ull;
    if (!g_running || (g_stopEvent && WaitForSingleObject(g_stopEvent, 0) == WAIT_OBJECT_0))
        return -1;

    HANDLE pipe = INVALID_HANDLE_VALUE;
    for (;;) {
        if (!g_running || (g_stopEvent && WaitForSingleObject(g_stopEvent, 0) == WAIT_OBJECT_0))
            return -1;
        pipe = CreateFileW(g_askPipeName.c_str(), GENERIC_READ | GENERIC_WRITE, 0, NULL,
                           OPEN_EXISTING,
                           FILE_FLAG_OVERLAPPED | SECURITY_SQOS_PRESENT | SECURITY_IDENTIFICATION,
                           NULL);
        if (pipe != INVALID_HANDLE_VALUE) break;
        DWORD e = GetLastError();
        if (e != ERROR_PIPE_BUSY) {
            Log("[ask] 桌面确认窗口不可用（%lu），拒绝 %s host=%s", e, rd.exe.c_str(),
                host.empty() ? "(ip/ech)" : host.c_str());
            return -1;
        }
        ULONGLONG now = GetTickCount64();
        if (now >= deadline) return -1;
        // Short waits keep service stop responsive while the pipe is busy.
        WaitNamedPipeW(g_askPipeName.c_str(),
                       (DWORD)(std::min<ULONGLONG>)(deadline - now, 100));
    }
    if (!AskServerTrusted(pipe)) {
        Log("[ask] 拒绝非 NetPenApp 的确认端点");
        CloseHandle(pipe);
        return -1;
    }

    char line[2048];
    int len = _snprintf_s(line, sizeof(line), _TRUNCATE, "ASK\t%s\t%lu\t%s\t%s\t%d\n",
                          AskField(rd.exe, 120).c_str(), (unsigned long)rd.pid,
                          AskField(host, 255).c_str(), AskField(rule, 300).c_str(),
                          timeoutSec);
    if (len <= 0) { CloseHandle(pipe); return -1; }
    DWORD done = 0;
    if (!AskPipeIo(pipe, true, line, (DWORD)len, &done, deadline) || done != (DWORD)len) {
        CloseHandle(pipe);
        return -1;
    }
    char reply[64] = "";
    if (!AskPipeIo(pipe, false, reply, sizeof(reply) - 1, &done, deadline) || done == 0) {
        CloseHandle(pipe);
        return -1;
    }
    CloseHandle(pipe);
    reply[done < sizeof(reply) ? done : sizeof(reply) - 1] = 0;
    std::string r(reply);
    while (!r.empty() && (unsigned char)r.back() <= ' ') r.pop_back();
    if (r == "ALLOW") return 1;
    if (r == "DENY") return 0;
    return -1;
}

static void Utf8ToWideCopy(const std::string& s, wchar_t* dst, size_t cap)
{
    if (!dst || cap == 0) return;
    dst[0] = 0;
    if (s.empty()) return;
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), -1, dst, (int)cap);
    if (n <= 0) n = MultiByteToWideChar(CP_ACP, 0, s.c_str(), -1, dst, (int)cap);
    if (n <= 0) dst[0] = 0;
    dst[cap - 1] = 0;
}

// 将当前 g_rules 下发给 WFP 驱动（含 redirect 配置）。只应在 --wfp-redirect 模式调用。
static bool FitsDriverPolicy(const std::vector<Rule>& rules)
{
    if (rules.size() > NETPEN_MAX_RULES) return false;
    for (const auto& r : rules) {
        const auto name = Utf8Path(r.match);
        if (name.empty() || name.size() >= (r.fullPath ? NETPEN_MAX_IMAGE_PATH : NETPEN_MAX_IMAGE_NAME)) return false;
    }
    return true;
}

static bool PushDriverPolicy(const std::vector<Rule>& candidate)
{
    if (!g_wfpRedirect) return true;
    if (!FitsDriverPolicy(candidate)) { SetLastError(ERROR_BUFFER_OVERFLOW); return false; }
    if (g_dev == INVALID_HANDLE_VALUE) { SetLastError(ERROR_INVALID_HANDLE); return false; }
    NETPEN_POLICY* p = new NETPEN_POLICY();
    memset(p, 0, sizeof(*p));
    p->version = NETPEN_PROTOCOL_VERSION;
    static UINT32 ver = 0;
    {
        p->policyVersion = ++ver;
        const size_t n = candidate.size();
        p->ruleCount = (UINT32)n;
        for (size_t i = 0; i < n; ++i) {
            const Rule& r = candidate[i];
            NETPEN_RULE& d = p->rules[i];
            d.policyId = (UINT32)(i + 1);
            d.action = r.action;
            d.proxyPort = r.proxyPort;
            if (r.fullPath) {
                d.flags = NETPEN_RULE_FLAG_FULL_PATH;
                Utf8ToWideCopy(r.match, d.imagePath, NETPEN_MAX_IMAGE_PATH);
                d.imageName[0] = 0;
            } else {
                d.flags = 0;
                Utf8ToWideCopy(r.match, d.imageName, NETPEN_MAX_IMAGE_NAME);
            }
        }
        p->redirect.enabled = 1;
        p->redirect.relayPid = (UINT32)GetCurrentProcessId();
        p->redirect.tcpPort = g_wfpTcpPort;
        p->redirect.dnsPort = g_wfpDnsPort;
    }
    DWORD bytes = 0;
    BOOL ok = DeviceIoControl(g_dev, NETPEN_IOCTL_SET_POLICY, p, sizeof(*p), NULL, 0, &bytes, NULL);
    DWORD err = ok ? 0 : GetLastError();
    Log("[wfp] push policy version=%u rules=%u tcp=%u dns=%u -> %s err=%lu",
        (unsigned)ver, (unsigned)p->ruleCount, (unsigned)g_wfpTcpPort, (unsigned)g_wfpDnsPort,
        ok ? "ok" : "failed", (unsigned long)err);
    delete p;
    if (!ok) SetLastError(err);
    return ok != FALSE;
}

// 立即重载 g_rulesPath 并清空判定缓存；成功返回规则条数，失败返回 -1（保留旧规则）。
static int ReloadRulesNow()
{
    if (!g_rulesMode) return -2;
    static std::mutex reloadMu;
    std::lock_guard<std::mutex> lock(reloadMu);
    std::vector<Rule> nr;
    DomainPolicyConfig np;
    if (!LoadRules(g_rulesPath, &nr, &np)) return -1;
    size_t cnt = nr.size();
    if (!PushDriverPolicy(nr)) return -3;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        g_rules.swap(nr);
        g_domainPolicy = std::move(np);
        ++g_decisionEpoch;
        g_decisions.clear();   // 新规则立即对新连接生效
    }
    return (int)cnt;
}

// 文件戳：大小 + 修改时间，用于检测规则文件变更
struct FileStamp {
    ULONGLONG size = 0;
    ULONGLONG mtime = 0;
    bool valid = false;
    bool operator==(const FileStamp& o) const {
        return valid == o.valid && size == o.size && mtime == o.mtime;
    }
};

static FileStamp GetFileStamp(const std::string& path)
{
    FileStamp s;
    WIN32_FILE_ATTRIBUTE_DATA d;
    if (!GetFileAttributesExW(Utf8Path(path).c_str(), GetFileExInfoStandard, &d)) return s;
    s.valid = true;
    s.size = ((ULONGLONG)d.nFileSizeHigh << 32) | d.nFileSizeLow;
    s.mtime = ((ULONGLONG)d.ftLastWriteTime.dwHighDateTime << 32) | d.ftLastWriteTime.dwLowDateTime;
    return s;
}

static void RulesWatchThread()
{
    FileStamp last = GetFileStamp(g_rulesPath);
    while (g_running) {
        for (int i = 0; i < 20 && g_running; ++i) Sleep(100);
        if (!g_running) break;
        FileStamp cur = GetFileStamp(g_rulesPath);
        if (cur == last) continue;
        last = cur;
        if (!cur.valid) {
            printf("[rules] 规则文件暂不可读，保留旧规则\n");
            fflush(stdout);
            continue;
        }
        // 稍等一下再读，避免编辑器写文件写到一半
        Sleep(150);
        int n = ReloadRulesNow();
        if (n >= 0) {
            printf("[rules] 检测到规则文件变更，已热加载 %d 条规则，判定缓存已清空\n", n);
        } else {
            printf("[rules] 无法应用新规则，保留旧规则\n");
        }
        fflush(stdout);
    }
}

// 按进程统计：文本表（控制管道 / 退出打印共用）
static std::string FormatProcStats()
{
    std::lock_guard<std::mutex> lk(g_mu);
    char line[512];
    std::string out;
    snprintf(line, sizeof(line), "%-24s %10s %10s %10s %10s %8s %6s %10s %10s\n",
             "PROCESS", "TCPPKT", "PROXIED", "BLOCKED", "UDPDROP", "CONNS", "ACTIVE", "UP(B)", "DOWN(B)");
    out += line;
    for (std::unordered_map<std::string, ProcStat>::const_iterator it = g_procStats.begin();
         it != g_procStats.end(); ++it) {
        const ProcStat& s = it->second;
        snprintf(line, sizeof(line), "%-24s %10llu %10llu %10llu %10llu %8llu %6llu %10llu %10llu\n",
                 it->first.c_str(), s.tcpPkts, s.proxiedPkts, s.blockedPkts, s.udpDropped,
                 s.conns, s.activeConns, s.bytesUp, s.bytesDown);
        out += line;
    }
    return out;
}

// 按进程统计 JSON 字符串（控制管道 statsjson / 可视化控制台用）
static std::string FormatProcStatsJson()
{
    // Only snapshot under the hot packet lock. Encoding, escaping and file I/O
    // must not hold up new decisions or completion processing.
    std::vector<std::pair<std::string, ProcStat>> rows;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        rows.assign(g_procStats.begin(), g_procStats.end());
    }
    std::ostringstream out;
    out << "{\"ts\":" << GetTickCount64() << ",\"processes\":[";
    bool first = true;
    for (const auto& row : rows) {
        const ProcStat& v = row.second;
        if (!first) out << ',';
        out << "{\"exe\":\"" << JsonEscape(row.first)
            << "\",\"tcpPkts\":" << v.tcpPkts << ",\"proxiedPkts\":" << v.proxiedPkts
            << ",\"blockedPkts\":" << v.blockedPkts << ",\"udpDropped\":" << v.udpDropped
            << ",\"conns\":" << v.conns << ",\"activeConns\":" << v.activeConns
            << ",\"upBytes\":" << v.bytesUp << ",\"downBytes\":" << v.bytesDown << "}";
        first = false;
    }
    out << "]}";
    return out.str();
}

static void WriteProcStatsFile()
{
    if (g_statsFile.empty()) return;
    const std::string body = FormatProcStatsJson() + "\n";
    const std::wstring path = Utf8Path(g_statsFile);
    const std::wstring tmp = path + L"." + std::to_wstring(GetCurrentProcessId()) + L"." +
        std::to_wstring(GetTickCount64()) + L".tmp";
    HANDLE file = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, NULL, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) return;
    DWORD n = 0;
    bool ok = body.size() <= MAXDWORD && WriteFile(file, body.data(), (DWORD)body.size(), &n, NULL) && n == body.size();
    CloseHandle(file);
    if (!ok || !MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) DeleteFileW(tmp.c_str());
}

static void StatsThread()
{
    while (g_running) {
        for (int i = 0; i < 50 && g_running; ++i) Sleep(100);
        if (!g_running) break;
        WriteProcStatsFile();
    }
}

// 客户端在线监测（见 g_requireClient 注释）：心跳超时 → 代理规则进程断网；心跳恢复 → 回到代理。
static void ClientWatchThread()
{
    bool first = true;
    while (g_running) {
        for (int i = 0; i < 4 && g_running; ++i) Sleep(50);   // 200ms 一轮
        if (!g_running) break;
        ULONGLONG last = g_clientLastSeenMs.load();
        ULONGLONG now = NowMs();
        bool alive = last != 0 && (now - last) < kClientAliveTimeoutMs;
        bool prev = g_clientAlive.load();
        if (alive != prev || first) {
            g_clientAlive = alive;
            g_clientStateChangeMs = now;
            {
                // 状态翻转：立刻作废所有五元组决策缓存，避免 30 秒 TTL 内继续按旧状态放行/代理
                std::lock_guard<std::mutex> lk(g_mu);
                ++g_decisionEpoch;
                g_decisions.clear();
            }
            if (alive)
                Log("[client] NetPenApp 客户端心跳正常 → 命中 proxy 规则的进程恢复正常代理");
            else
                Log("[client] NetPenApp 客户端未运行（或心跳超时）→ 命中 proxy 规则的进程已断网（fail-closed 阻断）");
            first = false;
        }
    }
}

// The normal tray only needs stats and reload. Stopping a Windows service
// through this compatibility command additionally requires an elevated client.
static bool CtlClientElevated(HANDLE pipe)
{
    ULONG pid = 0;
    if (!GetNamedPipeClientProcessId(pipe, &pid) || !pid) return false;
    HANDLE process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process) return false;
    HANDLE token = NULL;
    bool elevated = false;
    if (OpenProcessToken(process, TOKEN_QUERY, &token)) {
        TOKEN_ELEVATION elevation{};
        DWORD n = 0;
        elevated = GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &n)
                   && elevation.TokenIsElevated != 0;
        CloseHandle(token);
    }
    CloseHandle(process);
    return elevated;
}

// 控制管道：托盘/脚本发一行命令（stats / reload / stop），回文本。
static void HandleCtlPipe(HANDLE h)
{
    char buf[512];
    DWORD rd = 0;
    if (!ReadFile(h, buf, sizeof(buf) - 1, &rd, NULL)) return;
    buf[rd] = 0;
    std::string cmd(buf);
    while (!cmd.empty() && (cmd.back() == '\r' || cmd.back() == '\n' || cmd.back() == ' ')) cmd.pop_back();
    std::string resp;
    if (cmd == "stats") {
        resp = FormatProcStats();
    } else if (cmd == "statsjson") {
        resp = FormatProcStatsJson();
        resp += "\n";
    } else if (cmd == "reload") {
        int n = ReloadRulesNow();
        if (n == -2) resp = "error: 当前不是 --rules 模式\n";
        else if (n == -3) resp = "error: 驱动未接受完整规则，保留旧规则\n";
        else if (n < 0) resp = "error: 规则解析失败，保留旧规则（详情见 relay 日志）\n";
        else { char t[64]; sprintf_s(t, "ok: reloaded %d rules\n", n); resp = t; }
    } else if (cmd == "stop" && g_serviceMode && !CtlClientElevated(h)) {
        resp = "error: 请以管理员身份停止服务\n";
    } else if (cmd == "stop") {
        resp = "ok: stopping\n";
        DWORD w = 0;
        WriteFile(h, resp.data(), (DWORD)resp.size(), &w, NULL);
        FlushFileBuffers(h);
        g_running = false;
        if (g_stopEvent) SetEvent(g_stopEvent);
        if (g_handleOut != INVALID_HANDLE_VALUE) WinDivertShutdown(g_handleOut, WINDIVERT_SHUTDOWN_BOTH);
        if (g_handleLoop != INVALID_HANDLE_VALUE) WinDivertShutdown(g_handleLoop, WINDIVERT_SHUTDOWN_BOTH);
        return;
    } else if (cmd == "alive") {
        // NetPenApp 客户端心跳：刷新最后在线时间（watch 线程会切到 alive 状态）
        g_clientLastSeenMs = (unsigned long long)NowMs();
        resp = "ok: alive\n";
    } else if (cmd == "bye") {
        // 客户端正常退出：立刻视为离线（不等心跳超时）
        g_clientLastSeenMs = 0;
        resp = "ok: bye\n";
    } else {
        resp = "usage: stats | statsjson | reload | stop | alive | bye\n";
    }
    DWORD w = 0;
    WriteFile(h, resp.data(), (DWORD)resp.size(), &w, NULL);
    FlushFileBuffers(h);
}

static HANDLE CreateLocalControlPipe(const wchar_t* name)
{
    // Single server instance. Interactive access is needed by the existing
    // unelevated tray using GENERIC_READ | GENERIC_WRITE. No network clients.
    PSECURITY_DESCRIPTOR sd = NULL;
    if (!ConvertStringSecurityDescriptorToSecurityDescriptorW(
        L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;GRGW;;;IU)",SDDL_REVISION_1,&sd,NULL))
        return INVALID_HANDLE_VALUE;
    SECURITY_ATTRIBUTES sa{sizeof(sa),sd,FALSE};
    HANDLE pipe = CreateNamedPipeW(name, PIPE_ACCESS_DUPLEX|FILE_FLAG_FIRST_PIPE_INSTANCE,
                                  PIPE_TYPE_BYTE|PIPE_READMODE_BYTE|PIPE_WAIT|PIPE_REJECT_REMOTE_CLIENTS,
                                  1, 65536, 65536, 0, &sa);
    DWORD err = GetLastError();
    LocalFree(sd);
    if (pipe == INVALID_HANDLE_VALUE) SetLastError(err);
    return pipe;
}

static DWORD WINAPI CtlPipeThread(LPVOID)
{
    HANDLE h = INVALID_HANDLE_VALUE;
    while (g_running) {
        if (h == INVALID_HANDLE_VALUE) h = CreateLocalControlPipe(kCtlPipeName);
        if (h == INVALID_HANDLE_VALUE) { Sleep(500); continue; }
        BOOL connected = ConnectNamedPipe(h, NULL) || GetLastError() == ERROR_PIPE_CONNECTED;
        if (connected) HandleCtlPipe(h);
        DisconnectNamedPipe(h);
    }
    if (h != INVALID_HANDLE_VALUE) CloseHandle(h);
    return 0;
}

// 自测用：判断 pid 的进程映像名是否等于 wantLower（小写比较）。
static bool ProcessImageNameMatches(UINT32 pid, const std::string& wantLower)
{
    std::string full;
    if (!GetProcessImagePathLower(pid, &full)) return false;
    return BaseNameOf(full) == wantLower;
}

static FlowDecision DecideTcp(const FlowKey& k)
{
    ULONGLONG now = NowMs();
    unsigned long long epoch;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        epoch = g_decisionEpoch;
        auto it = g_decisions.find(k);
        if (it != g_decisions.end() && now - it->second.ts < 30000 &&
            (!g_requireClient || it->second.ts > g_clientStateChangeMs.load()))
            return it->second;
    }
    FlowDecision d;
    d.action = NetPenActionDirect;
    d.ts = now;
    UINT32 pid = FindPidForTcp(k);
    d.pid = pid;
    if (pid != 0) d.exe = ExeNameOfPid(pid);   // 按进程统计用
    if (g_rulesMode) {
        // 纯用户态策略表：按进程树匹配（自身优先，子进程继承父进程规则；规则可热加载）。
        Rule r;
        if (MatchRuleByPid(pid, &r, &d.sessionRoot, &d.sessionExe, &d.sessionFull)) {
            d.action = r.action;
            d.proxyPort = r.proxyPort;
        }
    } else if (!g_testExe.empty() || !g_testBlockExe.empty()) {
        // 自测模式：不查驱动，按 exe 名 + 目的端口强制判定 Proxy / Block 或直通。
        if (!g_testExe.empty() && pid != 0 && k.remotePort == g_testDstPort &&
            ProcessImageNameMatches(pid, g_testExe)) {
            d.action = NetPenActionProxy;
            d.proxyPort = g_testListenPort;
        } else if (!g_testBlockExe.empty() && pid != 0 && k.remotePort == g_testBlockDstPort &&
                   ProcessImageNameMatches(pid, g_testBlockExe)) {
            d.action = NetPenActionBlock;
        }
    } else if (pid != 0) {
        NETPEN_PROCESS_INFO info;
        memset(&info, 0, sizeof(info));
        if (QueryDriverProcess(pid, &info)) {
            d.action = info.action;
            d.proxyPort = info.proxyPort;
        }
    } else {
        NETPEN_FLOW_INFO info;
        memset(&info, 0, sizeof(info));
        if (QueryDriverFlow(k, IPPROTO_TCP, &info)) {
            d.action = info.action;
            d.proxyPort = info.proxyPort;
            d.pid = info.pid;
        }
    }
    if (g_requireClient && d.action == NetPenActionProxy && !g_clientAlive.load()) {
        // 客户端（NetPenApp）未运行：proxy 规则降级为 Block —— 丢包=不联网，且不会直连泄漏
        d.action = NetPenActionBlock;
        d.proxyPort = 0;
    }
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (epoch != g_decisionEpoch) return d; // reloading must not cache obsolete results
        if (g_decisions.size() > 8192) g_decisions.clear();
        g_decisions[k] = d;
    }
    return d;
}

static FlowDecision DecideUdp(UINT8 isV6, const UINT32 addr[4], UINT16 localPort)
{
    FlowKey k;
    k.isV6 = isV6;
    k.localPort = localPort;
    memcpy(k.localAddr, addr, 16);
    // remotePort / remoteAddr 保持 0，表示按本地端点缓存的 UDP 结论。
    ULONGLONG now = NowMs();
    unsigned long long epoch;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        epoch = g_decisionEpoch;
        auto it = g_decisions.find(k);
        if (it != g_decisions.end() && now - it->second.ts < 30000 &&
            (!g_requireClient || it->second.ts > g_clientStateChangeMs.load()))
            return it->second;
    }
    FlowDecision d;
    d.action = NetPenActionDirect;
    d.ts = now;
    UINT32 pid = FindPidForUdp(isV6, addr, localPort);
    d.pid = pid;
    if (pid != 0) d.exe = ExeNameOfPid(pid);
    if (g_rulesMode) {
        Rule r;
        if (MatchRuleByPid(pid, &r, &d.sessionRoot, &d.sessionExe, &d.sessionFull)) d.action = r.action;
    } else if (pid != 0) {
        NETPEN_PROCESS_INFO info;
        memset(&info, 0, sizeof(info));
        if (QueryDriverProcess(pid, &info)) d.action = info.action;
    }
    if (g_requireClient && d.action == NetPenActionProxy && !g_clientAlive.load()) {
        d.action = NetPenActionBlock;   // 客户端未运行：proxy 规则进程的 UDP 同样不放过
    }
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (epoch != g_decisionEpoch) return d; // reloading must not cache obsolete results
        if (g_decisions.size() > 8192) g_decisions.clear();
        g_decisions[k] = d;
    }
    return d;
}

// ---------------------------------------------------------------------------
// 本地 relay 监听（每个 proxyPort 一个线程）
// ---------------------------------------------------------------------------
static unsigned long long RelayOneWay(SOCKET src, SOCKET dst)
{
    unsigned long long total = 0;
    char buf[16384];
    for (;;) {
        int n = recv(src, buf, (int)sizeof(buf), 0);
        if (n <= 0) break;
        int off = 0;
        while (off < n) {
            int m = send(dst, buf + off, n - off, 0);
            if (m <= 0) goto done;
            off += m;
        }
        total += (unsigned long long)n;
    }
done:
    shutdown(dst, SD_SEND);
    return total;
}

static SOCKET ConnectTcp(const char* host, UINT16 port)
{
    addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    char portStr[16];
    sprintf_s(portStr, "%u", (unsigned)port);
    addrinfo* res = NULL;
    if (getaddrinfo(host, portStr, &hints, &res) != 0 || !res) return INVALID_SOCKET;
    SOCKET s = INVALID_SOCKET;
    for (addrinfo* p = res; p; p = p->ai_next) {
        s = socket(p->ai_family, p->ai_socktype, p->ai_protocol);
        if (s == INVALID_SOCKET) continue;
        if (connect(s, p->ai_addr, (int)p->ai_addrlen) == 0) break;
        closesocket(s);
        s = INVALID_SOCKET;
    }
    freeaddrinfo(res);
    return s;
}

static std::atomic<bool> g_directBindEnabled(true);

static bool LooksLikeTunnelAdapter(const std::string& name)
{
    static const char* keys[] = {
        "tun", "tap", "wintun", "wireguard", "tailscale", "zerotier", "clash",
        "mihomo", "sing-box", "singbox", "v2ray", "xray", "openvpn", "nordlynx",
        "warp", "meta", "utun", "ppp", "sstap", "netch", "npg"
    };
    for (size_t i = 0; i < sizeof(keys) / sizeof(keys[0]); ++i) {
        if (name.find(keys[i]) != std::string::npos) return true;
    }
    return false;
}

static UINT32 PickPhysicalInterfaceIndex()
{
    ULONG size = 0;
    DWORD flags = GAA_FLAG_INCLUDE_GATEWAYS | GAA_FLAG_SKIP_ANYCAST |
                  GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
    GetAdaptersAddresses(AF_UNSPEC, flags, NULL, NULL, &size);
    if (size == 0) return 0;
    std::vector<unsigned char> mem(size);
    PIP_ADAPTER_ADDRESSES aa = (PIP_ADAPTER_ADDRESSES)mem.data();
    if (GetAdaptersAddresses(AF_UNSPEC, flags, NULL, aa, &size) != NO_ERROR) return 0;
    UINT32 bestWithGw = 0;
    UINT32 bestAny = 0;
    for (PIP_ADAPTER_ADDRESSES p = aa; p; p = p->Next) {
        if (p->OperStatus != IfOperStatusUp) continue;
        if (p->IfType == IF_TYPE_SOFTWARE_LOOPBACK || p->IfType == IF_TYPE_TUNNEL) continue;
        if (p->IfType != IF_TYPE_ETHERNET_CSMACD && p->IfType != IF_TYPE_IEEE80211) continue;
        char desc[512] = { 0 }, friendly[512] = { 0 };
        WideCharToMultiByte(CP_UTF8, 0, p->Description ? p->Description : L"", -1, desc, sizeof(desc) - 1, NULL, NULL);
        WideCharToMultiByte(CP_UTF8, 0, p->FriendlyName ? p->FriendlyName : L"", -1, friendly, sizeof(friendly) - 1, NULL, NULL);
        std::string label = LowerCopy(std::string(desc) + " " + friendly);
        if (LooksLikeTunnelAdapter(label)) continue;
        if (p->FirstGatewayAddress && p->FirstGatewayAddress->Address.lpSockaddr) {
            if (bestWithGw == 0) bestWithGw = p->IfIndex;
        }
        if (bestAny == 0) bestAny = p->IfIndex;
    }
    return bestWithGw ? bestWithGw : bestAny;
}

static UINT32 GetPhysicalInterfaceIndex()
{
    if (!g_physicalIfResolved.load()) {
        UINT32 idx = PickPhysicalInterfaceIndex();
        g_physicalIfIndex.store(idx);
        g_physicalIfResolved.store(true);
        if (idx) printf("[net] 物理出口网卡 IfIndex=%u（域名 direct 规则将绕过 TUN 绑定该网卡）\n", (unsigned)idx);
        else printf("[net] 未找到可用物理网卡，direct 规则将使用系统默认路由\n");
    }
    return g_physicalIfIndex.load();
}

static void ProcTreeThread()
{
    while (g_running) {
        RefreshProcessTree();
        for (int i = 0; i < 10 && g_running; ++i) Sleep(100);
    }
}

static void PhysicalIfWatchThread()
{
    while (g_running) {
        for (int i = 0; i < 50 && g_running; ++i) Sleep(100);
        if (!g_running) break;
        UINT32 oldIdx = GetPhysicalInterfaceIndex();
        UINT32 idx = PickPhysicalInterfaceIndex();
        if (idx != oldIdx) {
            g_physicalIfIndex.store(idx);
            Log("[net] 物理网卡变化: IfIndex %u -> %u", (unsigned)oldIdx, (unsigned)idx);
        }
    }
}

// 域名 direct 规则：直连原始目的 IP，并绑定物理网卡（IP_UNICAST_IF）以绕过 TUN 默认路由。
static SOCKET ConnectTcpDirectBound(const Redirect& rd)
{
    bool bindingWanted = g_directBindEnabled.load();
    UINT32 ifIdx = bindingWanted ? GetPhysicalInterfaceIndex() : 0;
    if (bindingWanted && ifIdx == 0) {
        Log("[direct] 未找到物理网卡，拒绝直连以避免经 TUN 泄漏（可用 --no-direct-bind 关闭绑定）");
        return INVALID_SOCKET;
    }
    SOCKET s = socket(rd.isV6 ? AF_INET6 : AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return INVALID_SOCKET;
    if (ifIdx != 0) {
        if (!rd.isV6) {
            DWORD v = htonl(ifIdx);   // IP_UNICAST_IF 要求网络字节序
            if (setsockopt(s, IPPROTO_IP, IP_UNICAST_IF, (char*)&v, sizeof(v)) != 0) {
                Log("[direct] IP_UNICAST_IF(%u) 失败 err=%d，拒绝直连以免泄漏", (unsigned)ifIdx, WSAGetLastError());
                closesocket(s);
                return INVALID_SOCKET;
            }
        } else {
            DWORD v = ifIdx;          // IPV6_UNICAST_IF 为主机字节序接口索引
            if (setsockopt(s, IPPROTO_IPV6, IPV6_UNICAST_IF, (char*)&v, sizeof(v)) != 0) {
                Log("[direct] IPV6_UNICAST_IF(%u) 失败 err=%d，拒绝直连以免泄漏", (unsigned)ifIdx, WSAGetLastError());
                closesocket(s);
                return INVALID_SOCKET;
            }
        }
    }
    if (!rd.isV6) {
        sockaddr_in sa;
        memset(&sa, 0, sizeof(sa));
        sa.sin_family = AF_INET;
        sa.sin_port = htons(rd.origPort);
        memcpy(&sa.sin_addr, rd.origAddr, 4);
        if (connect(s, (sockaddr*)&sa, sizeof(sa)) == 0) return s;
    } else {
        sockaddr_in6 sa;
        memset(&sa, 0, sizeof(sa));
        sa.sin6_family = AF_INET6;
        sa.sin6_port = htons(rd.origPort);
        memcpy(&sa.sin6_addr, rd.origAddr, 16);
        if (connect(s, (sockaddr*)&sa, sizeof(sa)) == 0) return s;
    }
    int e = WSAGetLastError();
    Log("[direct] 直连失败(%s) origPort=%u if=%u err=%d", rd.isV6 ? "v6" : "v4",
        (unsigned)rd.origPort, (unsigned)ifIdx, e);
    closesocket(s);
    return INVALID_SOCKET;
}

static bool SendAll(SOCKET s, const void* buf, size_t len)
{
    const char* p = (const char*)buf;
    size_t off = 0;
    while (off < len) {
        int m = send(s, p + off, (int)(len - off), 0);
        if (m <= 0) return false;
        off += m;
    }
    return true;
}

static bool RecvAll(SOCKET s, void* buf, size_t len)
{
    char* p = (char*)buf;
    size_t off = 0;
    while (off < len) {
        int m = recv(s, p + off, (int)(len - off), 0);
        if (m <= 0) return false;
        off += m;
    }
    return true;
}

enum HostParseState {
    HOST_NONE = -1,        // 已确定无法解析出域名（或明文协议无 Host），停止等待
    HOST_NEED_MORE = 0,    // 数据不完整，继续读（ClientHello 跨 TCP 分段/跨 TLS record）
    HOST_FOUND = 1,
};

static HostParseState ParseTlsClientHello(const std::vector<unsigned char>& hs, std::string* outHost)
{
    if (hs.size() < 4 || hs[0] != 0x01) return HOST_NONE;
    size_t bodyLen = ((size_t)hs[1] << 16) | ((size_t)hs[2] << 8) | hs[3];
    if (bodyLen > 131072) return HOST_NONE;
    if (hs.size() < 4 + bodyLen) return HOST_NEED_MORE;
    const unsigned char* d = hs.data();
    size_t p = 4;
    size_t end = 4 + bodyLen;
    if (p + 2 + 32 > end) return HOST_NONE;
    p += 2 + 32;   // legacy_version + random
    if (p + 1 > end) return HOST_NONE;
    size_t sidLen = d[p];
    p += 1 + sidLen;
    if (p > end || p + 2 > end) return HOST_NONE;
    size_t csLen = ((size_t)d[p] << 8) | d[p + 1];
    p += 2 + csLen;
    if (p > end || p + 1 > end) return HOST_NONE;
    size_t compLen = d[p];
    p += 1 + compLen;
    if (p > end) return HOST_NONE;
    if (p == end) return HOST_NONE;     // 没有扩展 → 无 SNI
    if (p + 2 > end) return HOST_NONE;
    size_t extLen = ((size_t)d[p] << 8) | d[p + 1];
    p += 2;
    if (p + extLen > end) {             // 扩展长度完整但总长不符；若已有多余数据按完整处理
        extLen = end - p;
    }
    size_t extEnd = p + extLen;
    while (p + 4 <= extEnd) {
        unsigned type = ((unsigned)d[p] << 8) | d[p + 1];
        size_t elen = ((size_t)d[p + 2] << 8) | d[p + 3];
        p += 4;
        if (p + elen > extEnd) break;
        if (type == 0x0000 && elen >= 5) {
            size_t q = p + 2;
            size_t qe = p + elen;
            if (q > qe) break;
            while (q + 3 <= qe) {
                unsigned nt = d[q];
                size_t nl = ((size_t)d[q + 1] << 8) | d[q + 2];
                q += 3;
                if (q + nl > qe) break;
                if (nt == 0 && nl > 0 && nl <= 253) {
                    std::string h((const char*)d + q, nl);
                    bool ok = true;
                    for (char ch : h) {
                        unsigned char c = (unsigned char)ch;
                        if (!(isalnum(c) || ch == '.' || ch == '-' || ch == '_')) { ok = false; break; }
                    }
                    if (ok) {
                        *outHost = NormalizeHost(h);
                        return HOST_FOUND;
                    }
                }
                q += nl;
            }
        }
        p += elen;
    }
    return HOST_NONE;
}

static HostParseState SniffTlsHost(const std::vector<unsigned char>& buf, std::string* outHost)
{
    // 把连续的 TLS Handshake record 拼成一条完整 ClientHello，支持跨 TCP 分段与跨 TLS record。
    std::vector<unsigned char> hs;
    size_t p = 0;
    while (p < buf.size()) {
        if (p + 5 > buf.size()) return HOST_NEED_MORE;
        if (buf[p] != 0x16) return HOST_NONE;
        size_t recLen = ((size_t)buf[p + 3] << 8) | buf[p + 4];
        if (recLen == 0 || recLen > 18432) return HOST_NONE;
        size_t avail = buf.size() - (p + 5);
        size_t take = recLen < avail ? recLen : avail;
        hs.insert(hs.end(), buf.begin() + p + 5, buf.begin() + p + 5 + take);
        if (hs.size() >= 4) {
            if (hs[0] != 0x01) return HOST_NONE;
            size_t bodyLen = ((size_t)hs[1] << 16) | ((size_t)hs[2] << 8) | hs[3];
            if (bodyLen > 131072) return HOST_NONE;
            if (hs.size() >= 4 + bodyLen) {
                HostParseState st = ParseTlsClientHello(hs, outHost);
                return st == HOST_NEED_MORE ? HOST_NONE : st;
            }
        }
        if (avail < recLen) return HOST_NEED_MORE;
        p += 5 + recLen;
    }
    return HOST_NEED_MORE;
}

static const char* kHttpMethods[] = {
    "GET ", "POST ", "PUT ", "HEAD ", "DELETE ", "OPTIONS ", "CONNECT ", "PATCH ", "TRACE "
};

static bool HttpPrefixState(const std::vector<unsigned char>& buf, bool* isHttp)
{
    *isHttp = false;
    std::string head((const char*)buf.data(), buf.size() < 12 ? buf.size() : 12);
    bool prefix = true;
    const size_t nm = sizeof(kHttpMethods) / sizeof(kHttpMethods[0]);
    for (size_t i = 0; i < nm; ++i) {
        size_t ml = strlen(kHttpMethods[i]);
        if (head.size() >= ml) {
            if (head.compare(0, ml, kHttpMethods[i]) == 0) { *isHttp = true; return true; }
        } else {
            if (head.compare(0, head.size(), kHttpMethods[i], head.size()) != 0) prefix = false;
        }
    }
    return prefix;   // true 表示只是 HTTP 方法前缀，需继续等
}

static HostParseState SniffHttpHost(const std::vector<unsigned char>& buf, std::string* outHost)
{
    const size_t MAX_HTTP = 8192;
    size_t n = buf.size() < MAX_HTTP ? buf.size() : MAX_HTTP;
    std::string s((const char*)buf.data(), n);
    bool anyMethod = false;
    for (size_t i = 0; i < sizeof(kHttpMethods) / sizeof(kHttpMethods[0]); ++i) {
        size_t ml = strlen(kHttpMethods[i]);
        if (s.size() >= ml && s.compare(0, ml, kHttpMethods[i]) == 0) { anyMethod = true; break; }
    }
    if (!anyMethod) {
        if (buf.size() < MAX_HTTP) {
            bool isHttp = false;
            if (HttpPrefixState(buf, &isHttp)) return HOST_NEED_MORE;
        }
        return HOST_NONE;
    }
    size_t hdrEnd = s.find("\r\n\r\n");
    size_t eol = s.find("\r\n");
    if (eol == std::string::npos) {
        if (buf.size() >= MAX_HTTP) return HOST_NONE;
        return HOST_NEED_MORE;
    }
    if (hdrEnd == std::string::npos && buf.size() < MAX_HTTP) return HOST_NEED_MORE;
    size_t q = eol + 2;
    size_t limit = (hdrEnd == std::string::npos) ? s.size() : hdrEnd + 2;
    while (q < limit) {
        size_t nlz = s.find("\r\n", q);
        if (nlz == std::string::npos) nlz = limit;
        if (nlz == q) break;
        std::string hdr = s.substr(q, nlz - q);
        if (hdr.size() >= 5) {
            std::string low = LowerCopy(hdr.substr(0, 5));
            if (low == "host:") {
                size_t v = hdr.find_first_not_of(" \t", 5);
                if (v == std::string::npos) return HOST_NONE;
                std::string host = hdr.substr(v);
                while (!host.empty() && (host.back() == ' ' || host.back() == '\t')) host.pop_back();
                if (!host.empty() && host[0] == '[') {
                    size_t rb = host.find(']');
                    if (rb != std::string::npos) {
                        *outHost = NormalizeHost(host.substr(0, rb + 1));
                        return HOST_FOUND;
                    }
                }
                size_t colon = host.rfind(':');
                if (colon != std::string::npos) host = host.substr(0, colon);
                host = NormalizeHost(host);
                if (!host.empty()) { *outHost = host; return HOST_FOUND; }
                return HOST_NONE;
            }
        }
        q = nlz + 2;
    }
    return HOST_NONE;
}

static HostParseState SniffHostBuffer(const std::vector<unsigned char>& buf, std::string* outHost)
{
    outHost->clear();
    if (buf.empty()) return HOST_NEED_MORE;
    if (buf[0] == 0x16) return SniffTlsHost(buf, outHost);
    bool isHttp = false;
    bool couldBeHttp = HttpPrefixState(buf, &isHttp);
    if (isHttp) return SniffHttpHost(buf, outHost);
    if (couldBeHttp) return HOST_NEED_MORE;
    return HOST_NONE;
}

// 兼容旧调用（单缓冲一次性解析）
static std::string ParseSni(const unsigned char* d, size_t n)
{
    std::vector<unsigned char> b(d, d + n);
    std::string h;
    if (n > 0 && d[0] == 0x16 && SniffHostBuffer(b, &h) == HOST_FOUND) return h;
    return "";
}

// 在上游 SOCKS5 上发起 CONNECT 到原始目的地址。配置了用户名/密码时支持 RFC 1929 认证。
// host 非空时用域名方式（ATYP=0x03）CONNECT，让上游（自由猫）能按域名分流。
static bool Socks5Connect(SOCKET u, const Redirect& rd, const std::string& host)
{
    // 方法协商：有凭据时提供 [无认证(0x00), 用户名密码(0x02)]；无凭据只提供无认证
    std::vector<UINT8> hello;
    hello.push_back(0x05);
    if (!g_socksUser.empty()) {
        hello.push_back(0x02);
        hello.push_back(0x00);
        hello.push_back(0x02);
    } else {
        hello.push_back(0x01);
        hello.push_back(0x00);
    }
    if (!SendAll(u, hello.data(), hello.size())) return false;
    UINT8 rep[2] = { 0, 0 };
    if (!RecvAll(u, rep, 2)) return false;
    if (rep[0] != 0x05) return false;
    if (rep[1] == 0x02) {
        if (g_socksUser.empty() || g_socksUser.size() > 255 || g_socksPass.size() > 255) return false;
        std::vector<UINT8> auth;
        auth.push_back(0x01);   // RFC 1929 VER
        auth.push_back((UINT8)g_socksUser.size());
        auth.insert(auth.end(), g_socksUser.begin(), g_socksUser.end());
        auth.push_back((UINT8)g_socksPass.size());
        auth.insert(auth.end(), g_socksPass.begin(), g_socksPass.end());
        if (!SendAll(u, auth.data(), auth.size())) return false;
        UINT8 ar[2] = { 0, 0 };
        if (!RecvAll(u, ar, 2)) return false;
        if (ar[0] != 0x01 || ar[1] != 0x00) return false;
    } else if (rep[1] != 0x00) {
        return false;
    }

    std::vector<UINT8> req;
    req.push_back(0x05);
    req.push_back(0x01);   // CONNECT
    req.push_back(0x00);
    if (!host.empty() && host.size() <= 253) {
        req.push_back(0x03);   // 域名
        req.push_back((UINT8)host.size());
        req.insert(req.end(), host.begin(), host.end());
    } else if (!rd.isV6) {
        req.push_back(0x01);   // IPv4
        const UINT8* a = (const UINT8*)rd.origAddr;
        req.insert(req.end(), a, a + 4);
    } else {
        req.push_back(0x04);   // IPv6
        const UINT8* a = (const UINT8*)rd.origAddr;
        req.insert(req.end(), a, a + 16);
    }
    // 注意：rd.origPort 已是主机字节序，SOCKS5 请求里要按网络序（大端）两字节写入。
    req.push_back((UINT8)((rd.origPort >> 8) & 0xFF));
    req.push_back((UINT8)(rd.origPort & 0xFF));
    if (!SendAll(u, req.data(), req.size())) return false;

    UINT8 hdr[4];
    if (!RecvAll(u, hdr, 4)) return false;
    if (hdr[0] != 0x05 || hdr[1] != 0x00) return false;
    size_t skip = 0;
    if (hdr[3] == 0x01) skip = 4 + 2;
    else if (hdr[3] == 0x04) skip = 16 + 2;
    else if (hdr[3] == 0x03) {
        UINT8 n = 0;
        if (!RecvAll(u, &n, 1)) return false;
        skip = (size_t)n + 2;
    } else return false;
    std::vector<UINT8> tail(skip);
    if (skip > 0 && !RecvAll(u, tail.data(), skip)) return false;
    return true;
}

static bool NormalizePeer(const sockaddr_in6& peer, ClientKey* out)
{
    memset(out, 0, sizeof(*out));
    if (peer.sin6_family == AF_INET6 && IN6_IS_ADDR_V4MAPPED(&peer.sin6_addr)) {
        out->isV6 = 0;
        out->addr[0] = *(const UINT32*)((const UINT8*)&peer.sin6_addr + 12);
    } else {
        out->isV6 = 1;
        memcpy(out->addr, &peer.sin6_addr, 16);
    }
    out->port = ntohs(peer.sin6_port);
    return true;
}

// ---------------------------------------------------------------------------
// IOCP 异步数据面：建连/握手完成后，双向转发由固定 IOCP 工作者线程驱动，
// 不再为每条连接创建一个转发线程。
// ---------------------------------------------------------------------------
#include "IocpPump.h"

static bool IocpLoopbackSelfTest()
{
    SOCKET l1 = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (l1 == INVALID_SOCKET) return false;
    sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = 0;
    if (bind(l1, (sockaddr*)&a, sizeof(a)) != 0 || listen(l1, 4) != 0) { closesocket(l1); return false; }
    int alen = sizeof(a);
    getsockname(l1, (sockaddr*)&a, &alen);
    SOCKET client = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (client == INVALID_SOCKET || connect(client, (sockaddr*)&a, sizeof(a)) != 0) {
        closesocket(l1); if (client != INVALID_SOCKET) closesocket(client); return false;
    }
    SOCKET pump0 = accept(l1, NULL, NULL);
    closesocket(l1);
    if (pump0 == INVALID_SOCKET) { closesocket(client); return false; }

    // 第二条本地连接：pump1 <-> echo service
    SOCKET l2 = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in b = a;
    b.sin_port = 0;
    if (bind(l2, (sockaddr*)&b, sizeof(b)) != 0 || listen(l2, 4) != 0) {
        closesocket(l2); closesocket(pump0); closesocket(client); return false;
    }
    int blen = sizeof(b);
    getsockname(l2, (sockaddr*)&b, &blen);
    SOCKET pump1 = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (pump1 == INVALID_SOCKET || connect(pump1, (sockaddr*)&b, sizeof(b)) != 0) {
        closesocket(l2); closesocket(pump0); closesocket(client);
        if (pump1 != INVALID_SOCKET) closesocket(pump1);
        return false;
    }
    SOCKET echo = accept(l2, NULL, NULL);
    closesocket(l2);
    if (echo == INVALID_SOCKET) { closesocket(pump0); closesocket(pump1); closesocket(client); return false; }

    std::thread echoThr([echo]() {
        char buf[256];
        for (;;) {
            int n = recv(echo, buf, sizeof(buf), 0);
            if (n <= 0) break;
            if (!SendAll(echo, buf, (size_t)n)) break;
            if (n >= 4 && memcmp(buf, "ping", 4) == 0) {
                // 继续等待客户端下一段数据，收到后就回显并关闭，让 pump 收到 EOF 退出
            }
        }
        shutdown(echo, SD_SEND);
        closesocket(echo);
    });

    DWORD rto = 5000;
    setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, (char*)&rto, sizeof(rto));
    setsockopt(client, SOL_SOCKET, SO_SNDTIMEO, (char*)&rto, sizeof(rto));
    Redirect rd;
    rd.exe = "selftest.exe";
    rd.origPort = 80;
    HANDLE done = CreateEventW(NULL, TRUE, FALSE, NULL);
    bool ok = false;
    std::thread setup([&]() {
        ok = done && IocpStartSession(pump0, pump1, rd, "selftest.local", "allow", "selftest",
                                      NowMs(), 0, done);
    });
    setup.join();
    if (!ok) { closesocket(pump0); closesocket(pump1); }
    if (ok) {
        const char* msg = "ping";
        ok = SendAll(client, msg, 4);
        char buf[8] = { 0 };
        ok = ok && RecvAll(client, buf, 4) && memcmp(buf, msg, 4) == 0;
        if (ok) {
            shutdown(client, SD_SEND);
            DWORD w = WaitForSingleObject(done, 5000);
            ok = (w == WAIT_OBJECT_0);
        }
    }
    closesocket(client);

    if (echoThr.joinable()) echoThr.join();
    if (done) CloseHandle(done);
    return ok;
}

static void ReportIocpSelfTest(bool ok)
{
    printf("iocp-loopback: %s\n", ok ? "PASS" : "FAIL");
}

static void HandleClient(SOCKET c, sockaddr_in6 peer)
{
    int nodelay = 1;
    setsockopt(c, IPPROTO_TCP, TCP_NODELAY, (char*)&nodelay, sizeof(nodelay));

    ClientKey ck;
    NormalizePeer(peer, &ck);
    Redirect rd;
    bool found = false;
    if (g_wfpRedirect) {
        // WFP 重定向模式：取回被驱动改成 127.0.0.1:<tcpPort> 的原目的地址与端口，
        // 再按驱动重写前记录的本地端点反查原始 PID，并读取内核进程树标签。
        if (GetOriginalDestination(c, &rd.isV6, rd.origAddr, &rd.origPort)) {
            UINT32 pid = FindPidByTcpLocalEndpoint(ck.isV6, ck.addr, (UINT16)ck.port);
            if (pid != 0) {
                rd.pid = pid;
                rd.relayPort = g_wfpTcpPort;
                NETPEN_PROCESS_INFO pi;
                memset(&pi, 0, sizeof(pi));
                if (QueryDriverProcess(pid, &pi)) {
                    rd.exe = WideToUtf8(pi.imageName);
                    rd.sessionExe = WideToUtf8(pi.sessionImage);
                    rd.sessionRoot = pi.sessionRoot ? pi.sessionRoot : pid;
                }
                if (rd.exe.empty()) rd.exe = ExeNameOfPid(pid);
                if (rd.sessionExe.empty()) rd.sessionExe = rd.exe;
                UINT32 root = rd.sessionRoot ? rd.sessionRoot : pid;
                if (!GetProcessImagePathLower(root, &rd.sessionFull))
                    GetProcessImagePathLower(pid, &rd.sessionFull);
                rd.ts = 0;
                found = true;
            } else {
                Log("[wfp] accept %s:%u no original pid (orig %u)", ck.isV6 ? "v6" : "v4", ck.port,
                    (unsigned)rd.origPort);
            }
        } else {
            Log("[wfp] SO_ORIGINAL_DST unavailable err=%d", WSAGetLastError());
        }
    } else {
        std::lock_guard<std::mutex> lk(g_mu);
        auto it = g_redirects.find(ck);
        if (it != g_redirects.end()) { rd = it->second; rd.ts = 0; found = true; }
    }
    if (!found) {
        Log("[relay] accept %s:%u but no redirect mapping", ck.isV6 ? "v6" : "v4", ck.port);
        closesocket(c);
        return;
    }
    ULONGLONG startMs = NowMs();

    // 读客户端首段数据并增量嗅探域名（TLS SNI / HTTP Host）：
    // ClientHello 跨 TCP 分段或跨 TLS record 时继续等待，最长 2.5 秒、最多 16KB。
    std::string sniffHost;
    std::vector<unsigned char> firstData;
    {
        ULONGLONG deadline = startMs + 2500;
        bool gotAny = false;
        for (;;) {
            int waitMs = 2500;
            if (gotAny) {
                ULONGLONG now = NowMs();
                if (now >= deadline) break;
                waitMs = (int)(deadline - now);
                if (waitMs < 1) waitMs = 1;
            }
            DWORD rto = (DWORD)waitMs;
            setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, (char*)&rto, sizeof(rto));
            unsigned char tmp[4096];
            int n = recv(c, (char*)tmp, (int)sizeof(tmp), 0);
            if (n <= 0) break;
            gotAny = true;
            firstData.insert(firstData.end(), tmp, tmp + n);
            HostParseState st = SniffHostBuffer(firstData, &sniffHost);
            if (st == HOST_FOUND || st == HOST_NONE) break;
            if (firstData.size() >= 16384) break;
        }
        DWORD zero = 0;
        setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, (char*)&zero, sizeof(zero));
    }

    // 域名策略（仅 --rules 模式且 @ 指令启用时）：allow/deny/ask/direct
    DomainDecision dd;
    dd.action = DomainAllow;
    dd.rule = "legacy";
    int askTimeout = 10;
    std::string selfFull;
    if (rd.pid != 0) GetProcessImagePathLower(rd.pid, &selfFull);
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (g_domainPolicy.enabled) {
            dd = DecideDomainWithPolicy(g_domainPolicy, rd.sessionFull, rd.sessionExe,
                                        selfFull, rd.exe, sniffHost);
            askTimeout = g_domainPolicy.askTimeoutSec;
        }
    }

    if (dd.action == DomainDeny) {
        g_statDomainDenied++;
        StatsBump(rd.exe, 2);
        Log("[policy] deny %s %s:%u host=%s rule=%s", rd.exe.c_str(), ck.isV6 ? "v6" : "v4",
            (unsigned)rd.origPort, sniffHost.empty() ? "(ip/ech)" : sniffHost.c_str(), dd.rule.c_str());
        WriteAudit(rd, sniffHost, "deny", dd.rule,
                   dd.reason.empty() ? "domain-deny" : dd.reason, 0, 0, NowMs() - startMs);
        closesocket(c);
        return;
    }
    if (dd.action == DomainAsk) {
        g_statDomainAsk++;
        Log("[policy] ask %s host=%s rule=%s：等待桌面确认，%d 秒后超时拒绝", rd.exe.c_str(),
            sniffHost.empty() ? "(ip/ech)" : sniffHost.c_str(), dd.rule.c_str(), askTimeout);
        int ar = PromptDesktopAsk(rd, sniffHost, dd.rule, askTimeout);
        if (ar == 1) {
            Log("[policy] ask allowed by user: %s host=%s", rd.exe.c_str(),
                sniffHost.empty() ? "(ip/ech)" : sniffHost.c_str());
        } else {
            bool timedOut = (ar < 0);
            g_statDomainDenied++;
            StatsBump(rd.exe, 2);
            if (timedOut) {
                WriteAudit(rd, sniffHost, "ask-timeout", dd.rule, "ask-denied", 0, 0, NowMs() - startMs);
            } else {
                WriteAudit(rd, sniffHost, "ask-denied", dd.rule, "ask-denied", 0, 0, NowMs() - startMs);
            }
            closesocket(c);
            return;
        }
    }
    bool useDirect = (dd.action == DomainDirect);
    const char* decisionName = useDirect ? "direct" : "allow";

    SOCKET u = INVALID_SOCKET;
    if (useDirect) {
        g_statDirectTun++;
        u = ConnectTcpDirectBound(rd);
    } else {
        u = ConnectTcp(g_socksHost.c_str(), g_socksPort);
        if (u != INVALID_SOCKET) {
            setsockopt(u, IPPROTO_TCP, TCP_NODELAY, (char*)&nodelay, sizeof(nodelay));
            if (!Socks5Connect(u, rd, sniffHost)) {
                Log("[relay] socks5 handshake failed");
                WriteAudit(rd, sniffHost, decisionName, dd.rule, "socks5-failed", 0, 0, NowMs() - startMs);
                closesocket(u);
                closesocket(c);
                return;
            }
        }
    }
    if (u == INVALID_SOCKET) {
        if (useDirect) {
            WriteAudit(rd, sniffHost, decisionName, dd.rule, "direct-failed", 0, 0, NowMs() - startMs);
        } else {
            Log("[relay] cannot connect upstream %s:%u err=%d", g_socksHost.c_str(), g_socksPort, WSAGetLastError());
            WriteAudit(rd, sniffHost, decisionName, dd.rule, "connect-failed", 0, 0, NowMs() - startMs);
        }
        closesocket(c);
        return;
    }
    setsockopt(u, IPPROTO_TCP, TCP_NODELAY, (char*)&nodelay, sizeof(nodelay));
    g_statRelayConns++;
    if (useDirect) {
        Log("[relay] direct(bypass-tun) %s:%u -> %s:%u", rd.exe.empty() ? "?" : rd.exe.c_str(), ck.port,
            sniffHost.empty() ? "(ip)" : sniffHost.c_str(), rd.origPort);
    } else {
        Log("[relay] proxied %s:%u -> %s:%u via socks5", rd.exe.empty() ? "?" : rd.exe.c_str(), ck.port,
            sniffHost.empty() ? "(ip)" : sniffHost.c_str(), rd.origPort);
    }
    if (!firstData.empty()) {
        if (!SendAll(u, firstData.data(), firstData.size())) {
            WriteAudit(rd, sniffHost, decisionName, dd.rule, "send-failed", 0, 0, NowMs() - startMs);
            closesocket(u);
            closesocket(c);
            return;
        }
    }

    // 交给 IOCP 数据面异步双向转发；socket 所有权随之转移，此处不再关闭。
    if (!IocpStartSession(c, u, rd, sniffHost, decisionName, dd.rule, startMs,
                          firstData.size(), NULL)) {
        Log("[relay] IOCP start failed err=%d", WSAGetLastError());
        WriteAudit(rd, sniffHost, decisionName, dd.rule, "iocp-failed", 0, 0, NowMs() - startMs);
        closesocket(u);
        closesocket(c);
    }
}

// ---------------------------------------------------------------------------
// 内置 DNS 代理：UDP 53 被驱动重定向到 127.0.0.1:<dnsPort> 后，在这里解析问题域名，
// 按域名策略 deny / ask / direct / allow 分别回 NXDOMAIN、桌面确认、物理网卡直连
// 或经 SOCKS5 的 TCP DNS 上游。
// ---------------------------------------------------------------------------
static bool ParseDnsQuestion(const unsigned char* p, size_t n, std::string* qname,
                             UINT16* qtype, size_t* qend)
{
    if (!p || n < 12) return false;
    UINT16 qd = (UINT16)((p[4] << 8) | p[5]);
    if (qd < 1) return false;
    size_t off = 12;
    std::string name;
    int labels = 0;
    bool zero = false;
    while (off < n) {
        UINT8 l = p[off++];
        if (l == 0) { zero = true; break; }
        if ((l & 0xC0) != 0) return false;   // 问题段不应出现压缩指针
        if (off + l > n || l > 63) return false;
        if (!name.empty()) name.push_back('.');
        for (int i = 0; i < l; ++i) {
            char ch = (char)tolower((unsigned char)p[off + (size_t)i]);
            name.push_back(ch);
        }
        off += l;
        if (++labels > 127) return false;
    }
    if (!zero || off + 4 > n) return false;
    if (qtype) *qtype = (UINT16)((p[off] << 8) | p[off + 1]);
    off += 4;
    if (qend) *qend = off;
    if (qname) *qname = name;
    return true;
}

static std::vector<unsigned char> BuildDnsError(const unsigned char* q, size_t n, size_t qend, UINT8 rcode)
{
    std::vector<unsigned char> r;
    if (!q || n < 12 || qend < 12 || qend > n) return r;
    r.assign(q, q + 12);
    UINT16 flags = (UINT16)((q[2] << 8) | q[3]);
    UINT16 out = (UINT16)(0x8000u | (flags & 0x7900u) | 0x0080u | (rcode & 0x0Fu));
    r[2] = (unsigned char)(out >> 8);
    r[3] = (unsigned char)(out & 0xFF);
    r[4] = 0; r[5] = 1;   // QDCOUNT=1
    r[6] = 0; r[7] = 0;
    r[8] = 0; r[9] = 0;
    r[10] = 0; r[11] = 0;
    r.insert(r.end(), q + 12, q + qend);
    return r;
}

static bool ResolveUpstreamIPv4(const std::string& host, UINT16 port, Redirect* out)
{
    addrinfo hints;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    addrinfo* res = NULL;
    if (getaddrinfo(host.c_str(), NULL, &hints, &res) != 0 || !res) return false;
    sockaddr_in* sa = (sockaddr_in*)res->ai_addr;
    memset(out, 0, sizeof(*out));
    out->isV6 = 0;
    out->origAddr[0] = sa->sin_addr.s_addr;
    out->origPort = port;
    freeaddrinfo(res);
    return out->origPort != 0 && out->origAddr[0] != 0;
}

static bool DnsUdpDirect(const std::vector<unsigned char>& query, std::vector<unsigned char>* resp)
{
    Redirect up;
    if (!ResolveUpstreamIPv4(g_dnsUpstreamHost, g_dnsUpstreamPort, &up)) return false;
    bool bindingWanted = g_directBindEnabled.load();
    UINT32 ifIdx = bindingWanted ? GetPhysicalInterfaceIndex() : 0;
    if (bindingWanted && ifIdx == 0) {
        Log("[dns] 未找到物理网卡，拒绝直连 DNS 以避免经 TUN 泄漏");
        return false;
    }
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return false;
    if (ifIdx != 0) {
        DWORD v = htonl(ifIdx);
        if (setsockopt(s, IPPROTO_IP, IP_UNICAST_IF, (char*)&v, sizeof(v)) != 0) {
            Log("[dns] UDP IP_UNICAST_IF(%u) 失败 err=%d", (unsigned)ifIdx, WSAGetLastError());
            closesocket(s);
            return false;
        }
    }
    sockaddr_in sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin_family = AF_INET;
    sa.sin_port = htons(g_dnsUpstreamPort);
    sa.sin_addr.s_addr = up.origAddr[0];
    bool ok = false;
    if (sendto(s, (const char*)query.data(), (int)query.size(), 0, (sockaddr*)&sa, sizeof(sa)) > 0) {
        DWORD rto = 4000;
        setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (char*)&rto, sizeof(rto));
        resp->assign(65535, 0);
        int n = recvfrom(s, (char*)resp->data(), 65535, 0, NULL, NULL);
        if (n >= 12) {
            resp->resize((size_t)n);
            // 校验 DNS 事务 ID 与问题段一致，避免错配
            if ((*resp)[0] == query[0] && (*resp)[1] == query[1]) ok = true;
        }
    }
    closesocket(s);
    return ok;
}

static bool DnsSocksTcp(const std::vector<unsigned char>& query, std::vector<unsigned char>* resp)
{
    Redirect up;
    if (!ResolveUpstreamIPv4(g_dnsUpstreamHost, g_dnsUpstreamPort, &up)) return false;
    SOCKET u = ConnectTcp(g_socksHost.c_str(), g_socksPort);
    if (u == INVALID_SOCKET) return false;
    DWORD rto = 6000;
    setsockopt(u, SOL_SOCKET, SO_RCVTIMEO, (char*)&rto, sizeof(rto));
    setsockopt(u, SOL_SOCKET, SO_SNDTIMEO, (char*)&rto, sizeof(rto));
    if (!Socks5Connect(u, up, std::string())) {
        closesocket(u);
        return false;
    }
    if (query.size() > 65535) { closesocket(u); return false; }
    unsigned char lenp[2] = { (unsigned char)(query.size() >> 8), (unsigned char)(query.size() & 0xFF) };
    std::vector<unsigned char> wire;
    wire.reserve(query.size() + 2);
    wire.insert(wire.end(), lenp, lenp + 2);
    wire.insert(wire.end(), query.begin(), query.end());
    bool ok = SendAll(u, wire.data(), wire.size());
    unsigned char rlen[2] = { 0, 0 };
    if (ok) ok = RecvAll(u, rlen, 2);
    if (ok) {
        size_t n = ((size_t)rlen[0] << 8) | rlen[1];
        if (n < 12) ok = false;
        else {
            resp->resize(n);
            ok = RecvAll(u, resp->data(), n);
            if (ok && !((*resp)[0] == query[0] && (*resp)[1] == query[1])) ok = false;
        }
    }
    closesocket(u);
    return ok;
}

static void SendDnsReply(const sockaddr_storage& from, int fromlen, const std::vector<unsigned char>& resp)
{
    if (!resp.empty()) {
        sendto(g_dnsSock, (const char*)resp.data(), (int)resp.size(), 0,
               (const sockaddr*)&from, fromlen);
    }
}

static void DnsHandleQuery(std::vector<unsigned char> query, sockaddr_storage from, int fromlen)
{
    ULONGLONG startMs = NowMs();
    g_statDnsQueries++;
    std::string qname;
    UINT16 qtype = 0;
    size_t qend = 0;
    if (!ParseDnsQuestion(query.data(), query.size(), &qname, &qtype, &qend)) {
        g_statDnsFailed++;
        return;
    }
    std::vector<unsigned char> nx = BuildDnsError(query.data(), query.size(), qend, 3);
    std::vector<unsigned char> servfail = BuildDnsError(query.data(), query.size(), qend, 2);

    Redirect rd;
    UINT32 pid = FindPidByUdpLocalEndpoint(from);
    if (pid != 0) {
        rd.pid = pid;
        NETPEN_PROCESS_INFO pi;
        memset(&pi, 0, sizeof(pi));
        if (QueryDriverProcess(pid, &pi)) {
            rd.exe = WideToUtf8(pi.imageName);
            rd.sessionExe = WideToUtf8(pi.sessionImage);
            rd.sessionRoot = pi.sessionRoot ? pi.sessionRoot : pid;
        }
        if (rd.exe.empty()) rd.exe = ExeNameOfPid(pid);
        if (rd.sessionExe.empty()) rd.sessionExe = rd.exe;
        UINT32 root = rd.sessionRoot ? rd.sessionRoot : pid;
        if (!GetProcessImagePathLower(root, &rd.sessionFull))
            GetProcessImagePathLower(pid, &rd.sessionFull);
    }

    DomainDecision dd;
    dd.action = DomainAllow;
    dd.rule = "legacy";
    int askTimeout = 10;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (g_domainPolicy.enabled) {
            dd = DecideDomainWithPolicy(g_domainPolicy, rd.sessionFull, rd.sessionExe,
                                        std::string(), rd.exe, qname);
            askTimeout = g_domainPolicy.askTimeoutSec;
        }
    }
    if (dd.action == DomainDeny) {
        g_statDnsDenied++;
        StatsBump(rd.exe, 2);
        Log("[dns] deny %s %s rule=%s", rd.exe.empty() ? "?" : rd.exe.c_str(), qname.c_str(), dd.rule.c_str());
        WriteAudit(rd, qname, "dns-deny", dd.rule,
                   dd.reason.empty() ? "domain-deny" : dd.reason, 0, 0, NowMs() - startMs);
        SendDnsReply(from, fromlen, nx);
        return;
    }
    if (dd.action == DomainAsk) {
        g_statDomainAsk++;
        Log("[dns] ask %s host=%s rule=%s：等待桌面确认，%d 秒后超时拒绝",
            rd.exe.empty() ? "?" : rd.exe.c_str(), qname.c_str(), dd.rule.c_str(), askTimeout);
        int ar = PromptDesktopAsk(rd, qname, dd.rule, askTimeout);
        if (ar != 1) {
            g_statDnsDenied++;
            StatsBump(rd.exe, 2);
            WriteAudit(rd, qname, ar < 0 ? "ask-timeout" : "ask-denied", dd.rule,
                       "ask-denied", 0, 0, NowMs() - startMs);
            SendDnsReply(from, fromlen, nx);
            return;
        }
        Log("[dns] ask allowed by user: %s %s", rd.exe.c_str(), qname.c_str());
    }

    std::vector<unsigned char> resp;
    bool ok = false;
    const char* decision = "dns-allow";
    if (dd.action == DomainDirect) {
        decision = "dns-direct";
        ok = DnsUdpDirect(query, &resp);
        if (ok) { g_statDnsDirect++; g_statDirectTun++; }
    } else {
        ok = DnsSocksTcp(query, &resp);
        if (ok) g_statDnsAllowed++;
    }
    if (!ok) {
        g_statDnsFailed++;
        Log("[dns] %s %s failed (%s)", decision, qname.c_str(), rd.exe.empty() ? "?" : rd.exe.c_str());
        WriteAudit(rd, qname, decision, dd.rule, "dns-upstream-failed", 0, 0, NowMs() - startMs);
        SendDnsReply(from, fromlen, servfail);
        return;
    }
    WriteAudit(rd, qname, decision, dd.rule, "ok", query.size(), resp.size(), NowMs() - startMs);
    SendDnsReply(from, fromlen, resp);
}

static void DnsProxyMain()
{
    SOCKET s = socket(AF_INET6, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) {
        Log("[dns] socket failed err=%d", WSAGetLastError());
        return;
    }
    int v6only = 0;
    setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, (char*)&v6only, sizeof(v6only));
    sockaddr_in6 sa;
    memset(&sa, 0, sizeof(sa));
    sa.sin6_family = AF_INET6;
    sa.sin6_addr = in6addr_any;
    sa.sin6_port = htons(g_wfpDnsPort);
    if (bind(s, (sockaddr*)&sa, sizeof(sa)) != 0) {
        Log("[dns] bind :%u failed err=%d", (unsigned)g_wfpDnsPort, WSAGetLastError());
        closesocket(s);
        return;
    }
    g_dnsSock = s;
    DWORD rto = 500;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (char*)&rto, sizeof(rto));
    Log("[dns] listening on :%u upstream=%s:%u", (unsigned)g_wfpDnsPort,
        g_dnsUpstreamHost.c_str(), (unsigned)g_dnsUpstreamPort);
    while (g_running) {
        std::vector<unsigned char> buf(4096);
        sockaddr_storage from;
        int fromlen = sizeof(from);
        memset(&from, 0, sizeof(from));
        int n = recvfrom(s, (char*)buf.data(), (int)buf.size(), 0, (sockaddr*)&from, &fromlen);
        if (n <= 0) continue;
        buf.resize((size_t)n);
        std::thread([q = std::move(buf), from, fromlen]() mutable {
            DnsHandleQuery(std::move(q), from, fromlen);
        }).detach();
    }
    g_dnsSock = INVALID_SOCKET;
    closesocket(s);
}

struct ListenStart {
    HANDLE ready = CreateEventW(NULL, TRUE, FALSE, NULL);
    std::atomic<bool> ok{false};
    ~ListenStart() { if (ready) CloseHandle(ready); }
};

static void ListenerMain(UINT16 port, std::shared_ptr<ListenStart> st)
{
    SOCKET s = socket(AF_INET6, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) {
        printf("[relay] socket() failed: %d\n", WSAGetLastError());
        st->ok = false; SetEvent(st->ready); return;
    }
    int v6only = 0;
    setsockopt(s, IPPROTO_IPV6, IPV6_V6ONLY, (char*)&v6only, sizeof(v6only));
    int reuse = 1;
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (char*)&reuse, sizeof(reuse));
    sockaddr_in6 a;
    memset(&a, 0, sizeof(a));
    a.sin6_family = AF_INET6;
    a.sin6_addr = in6addr_any;
    a.sin6_port = htons(port);
    if (bind(s, (sockaddr*)&a, sizeof(a)) == SOCKET_ERROR) {
        printf("[relay] bind :%u failed: %d\n", (unsigned)port, WSAGetLastError());
        closesocket(s);
        st->ok = false; SetEvent(st->ready); return;
    }
    if (listen(s, SOMAXCONN) == SOCKET_ERROR) {
        printf("[relay] listen :%u failed: %d\n", (unsigned)port, WSAGetLastError());
        closesocket(s);
        st->ok = false; SetEvent(st->ready); return;
    }
    printf("[relay] listening on [::]:%u (双栈)\n", (unsigned)port);
    fflush(stdout);
    st->ok = true;
    SetEvent(st->ready);
    st.reset();
    while (g_running) {
        sockaddr_in6 peer;
        int plen = sizeof(peer);
        SOCKET c = accept(s, (sockaddr*)&peer, &plen);
        if (c == INVALID_SOCKET) {
            if (!g_running) break;
            Sleep(10);
            continue;
        }
        std::thread(HandleClient, c, peer).detach();
    }
    closesocket(s);
}

// 启动（若尚未启动）监听端口，并**阻塞等到 listen() 成功后才返回**。
// 否则 DNAT 后的 SYN 可能在 bind/listen 完成前进到本机协议栈，拿到 RST → 客户端 connect 直接失败。
static bool EnsureListener(UINT16 port)
{
    if (port == 0) return false;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        if (g_listeningPorts.count(port)) return true;
        g_listeningPorts.insert(port);
    }
    auto st = std::make_shared<ListenStart>();
    if (st->ready) std::thread(ListenerMain, port, st).detach();
    bool ok = st->ready && WaitForSingleObject(st->ready, 2000) == WAIT_OBJECT_0 && st->ok.load();
    if (!ok) {
        std::lock_guard<std::mutex> lk(g_mu);
        g_listeningPorts.erase(port);
    }
    return ok;
}

// ---------------------------------------------------------------------------
// 包解析辅助
// ---------------------------------------------------------------------------
struct PktInfo {
    bool isV6 = false;
    UINT8 proto = 0;
    UINT32 src[4] = { 0, 0, 0, 0 };
    UINT32 dst[4] = { 0, 0, 0, 0 };
    UINT16 srcPort = 0;   // 主机序
    UINT16 dstPort = 0;
    PWINDIVERT_IPHDR ip = NULL;
    PWINDIVERT_IPV6HDR ip6 = NULL;
    PWINDIVERT_TCPHDR tcp = NULL;
    PWINDIVERT_UDPHDR udp = NULL;
};

// DHCP / DHCPv6 端口：67/68（v4，服务器/客户端）、546/547（v6，客户端/服务器）。
// 这些包是链路协商用的（常见源 0.0.0.0、目的 255.255.255.255 或 fe80:: 组播），
// 必须原样放行；被 WinDivert 收走再回注会丢掉租约，导致认证页不弹。
static bool IsDhcpUdpPort(UINT16 port)
{
    return port == 67 || port == 68 || port == 546 || port == 547;
}

static bool ParsePkt(void* pkt, UINT len, PktInfo* pi)
{
    PWINDIVERT_IPHDR ip = NULL;
    PWINDIVERT_IPV6HDR ip6 = NULL;
    UINT8 proto = 0;
    PWINDIVERT_TCPHDR tcp = NULL;
    PWINDIVERT_UDPHDR udp = NULL;
    if (!WinDivertHelperParsePacket(pkt, len, &ip, &ip6, &proto, NULL, NULL, &tcp, &udp, NULL, NULL, NULL, NULL))
        return false;
    memset(pi, 0, sizeof(*pi));
    if (ip) {
        pi->isV6 = false;
        pi->src[0] = ip->SrcAddr;
        pi->dst[0] = ip->DstAddr;
    } else if (ip6) {
        pi->isV6 = true;
        memcpy(pi->src, ip6->SrcAddr, 16);
        memcpy(pi->dst, ip6->DstAddr, 16);
    } else return false;
    pi->proto = proto;
    pi->ip = ip;
    pi->ip6 = ip6;
    pi->tcp = tcp;
    pi->udp = udp;
    if (tcp) { pi->srcPort = ntohs(tcp->SrcPort); pi->dstPort = ntohs(tcp->DstPort); }
    else if (udp) { pi->srcPort = ntohs(udp->SrcPort); pi->dstPort = ntohs(udp->DstPort); }
    else return false;
    return true;
}

static bool Inject(HANDLE h, void* pkt, UINT len, WINDIVERT_ADDRESS* addr)
{
    UINT slen = 0;
    if (!WinDivertSend(h, pkt, len, &slen, addr)) {
        Log("[send] WinDivertSend failed: %d", GetLastError());
        return false;
    }
    return true;
}

// ---------------------------------------------------------------------------
// 出站（非回环）线程
// ---------------------------------------------------------------------------
static void ProcessOutPacket(UINT8* pkt, UINT len, WINDIVERT_ADDRESS addr)
{
    g_statOut++;
    PktInfo pi;
    if (!ParsePkt(pkt, len, &pi)) { Inject(g_handleOut, pkt, len, &addr); return; }

    if (pi.tcp) {
        FlowKey k;
        k.isV6 = pi.isV6 ? 1 : 0;
        k.localPort = pi.srcPort;
        k.remotePort = pi.dstPort;
        memcpy(k.localAddr, pi.src, 16);
        memcpy(k.remoteAddr, pi.dst, 16);

        FlowDecision d = DecideTcp(k);
        StatsBump(d.exe, 0);
        if (d.action == NetPenActionBlock) {
            g_statBlock++;
            StatsBump(d.exe, 2);
            return;   // 丢弃
        }
        if (d.action == NetPenActionProxy && d.proxyPort != 0) {
            ClientKey ck;
            ck.isV6 = k.isV6;
            ck.port = k.localPort;
            memcpy(ck.addr, k.localAddr, 16);

            UINT16 relayPort = d.proxyPort;
            {
                std::lock_guard<std::mutex> lk(g_mu);
                auto it = g_redirects.find(ck);
                if (it == g_redirects.end() ||
                    it->second.origPort != k.remotePort || it->second.isV6 != k.isV6 ||
                    memcmp(it->second.origAddr, k.remoteAddr, 16) != 0) {
                    Redirect rd;
                    rd.isV6 = k.isV6;
                    rd.relayPort = relayPort;
                    rd.origPort = k.remotePort;
                    memcpy(rd.origAddr, k.remoteAddr, 16);
                    rd.ts = NowMs();
                    rd.exe = d.exe;
                    rd.pid = d.pid;
                    rd.sessionRoot = d.sessionRoot ? d.sessionRoot : d.pid;
                    rd.sessionExe = d.sessionExe;
                    rd.sessionFull = d.sessionFull;
                    g_redirects[ck] = rd;
                } else {
                    it->second.ts = NowMs();
                }
            }
            if (!EnsureListener(relayPort)) {
                g_statListenFail++;   // 监听起不来就丢弃，避免明文泄漏
                Log("[proxy] listener :%u unavailable, packet dropped", relayPort);
                return;
            }

            // DNAT：目的改为发起端本机地址 + relayPort（同一地址族）。
            if (!pi.isV6) {
                pi.ip->DstAddr = pi.ip->SrcAddr;
                pi.tcp->DstPort = htons(relayPort);
            } else {
                memcpy(pi.ip6->DstAddr, pi.ip6->SrcAddr, 16);
                pi.tcp->DstPort = htons(relayPort);
            }
            WinDivertHelperCalcChecksums(pkt, len, &addr, 0);
            g_statProxy++;
            StatsBump(d.exe, 1);
            Inject(g_handleOut, pkt, len, &addr);
            return;
        }
        g_statDirect++;
        Inject(g_handleOut, pkt, len, &addr);
        return;
    }

    if (pi.udp) {
        // 双保险：即使上层 filter 被改动，DHCP/DHCPv6 也一律原样回注，不做进程归属判断。
        if (IsDhcpUdpPort(pi.srcPort) || IsDhcpUdpPort(pi.dstPort)) {
            Inject(g_handleOut, pkt, len, &addr);
            return;
        }
        FlowDecision du = DecideUdp(pi.isV6 ? 1 : 0, pi.src, pi.srcPort);
        if (du.action != NetPenActionDirect) {
            g_statUdpDrop++;   // 不做 UDP 转发，只防泄漏
            StatsBump(du.exe, 3);
            return;
        }
        Inject(g_handleOut, pkt, len, &addr);
        return;
    }

    Inject(g_handleOut, pkt, len, &addr);
}

static void OutThread()
{
    std::vector<UINT8> buf(65535 + 512);
    while (g_running) {
        UINT len = 0;
        WINDIVERT_ADDRESS addr;
        memset(&addr, 0, sizeof(addr));
        if (!WinDivertRecv(g_handleOut, buf.data(), (UINT)buf.size(), &len, &addr)) {
            if (!g_running) break;
            Sleep(1);
            continue;
        }
        ProcessOutPacket(buf.data(), len, addr);
    }
}

// ---------------------------------------------------------------------------
// 回环线程：把 relay 监听 socket 发出的包按映射改回原始远端
// ---------------------------------------------------------------------------
static void ProcessLoopPacket(UINT8* pkt, UINT len, WINDIVERT_ADDRESS addr)
{
    PktInfo pi;
    if (!ParsePkt(pkt, len, &pi) || !pi.tcp) {
        Inject(g_handleLoop, pkt, len, &addr);
        return;
    }

    ClientKey ck;
    ck.isV6 = pi.isV6 ? 1 : 0;
    ck.port = pi.dstPort;                 // 回包的目的端点 = 客户端端点
    memcpy(ck.addr, pi.dst, 16);

    Redirect rd;
    bool rewrite = false;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        auto it = g_redirects.find(ck);
        if (it != g_redirects.end() && it->second.relayPort == pi.srcPort) {
            rd = it->second;
            rewrite = true;
        }
    }

    if (rewrite) {
        if (!pi.isV6) {
            pi.ip->SrcAddr = rd.origAddr[0];
            pi.tcp->SrcPort = htons(rd.origPort);
        } else {
            memcpy(pi.ip6->SrcAddr, rd.origAddr, 16);
            pi.tcp->SrcPort = htons(rd.origPort);
        }
        WinDivertHelperCalcChecksums(pkt, len, &addr, 0);
        g_statLoopRewrite++;
    }
    Inject(g_handleLoop, pkt, len, &addr);
}

static void LoopThread()
{
    std::vector<UINT8> buf(65535 + 512);
    while (g_running) {
        UINT len = 0;
        WINDIVERT_ADDRESS addr;
        memset(&addr, 0, sizeof(addr));
        if (!WinDivertRecv(g_handleLoop, buf.data(), (UINT)buf.size(), &len, &addr)) {
            if (!g_running) break;
            Sleep(1);
            continue;
        }
        ProcessLoopPacket(buf.data(), len, addr);
    }
}

// ---------------------------------------------------------------------------
// 过期清理
// ---------------------------------------------------------------------------
static void CleanupThread()
{
    while (g_running) {
        for (int i = 0; i < 30 && g_running; ++i) Sleep(1000);
        if (!g_running) break;
        ULONGLONG now = NowMs();
        std::lock_guard<std::mutex> lk(g_mu);
        for (auto it = g_redirects.begin(); it != g_redirects.end();) {
            if (now - it->second.ts > 5 * 60 * 1000) it = g_redirects.erase(it);
            else ++it;
        }
        for (auto it = g_decisions.begin(); it != g_decisions.end();) {
            if (now - it->second.ts > 30000) it = g_decisions.erase(it);
            else ++it;
        }
    }
}

static void RequestStop()
{
    g_running = false;
    if (g_stopEvent) SetEvent(g_stopEvent);
    if (g_handleOut != INVALID_HANDLE_VALUE) WinDivertShutdown(g_handleOut, WINDIVERT_SHUTDOWN_BOTH);
    if (g_handleLoop != INVALID_HANDLE_VALUE) WinDivertShutdown(g_handleLoop, WINDIVERT_SHUTDOWN_BOTH);
}

static BOOL WINAPI CtrlHandler(DWORD type)
{
    (void)type;
    RequestStop();
    return TRUE;
}

// 真正干活的函数：控制台模式与服务模式共用。
static int RunRelay()
{
    if (g_rulesMode) {
        if (!LoadRules(g_rulesPath, &g_rules, &g_domainPolicy)) return 1;
        RefreshProcessTree();
    }

    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) { printf("WSAStartup failed\n"); return 1; }
    if (g_directBindEnabled.load()) GetPhysicalInterfaceIndex();

    if (g_wfpRedirect) {
        printf("[wfp] WFP 驱动重定向模式：TCP -> 127.0.0.1:%u，DNS(UDP53) -> 127.0.0.1:%u，上游 DNS %s:%u\n",
               (unsigned)g_wfpTcpPort, (unsigned)g_wfpDnsPort,
               g_dnsUpstreamHost.c_str(), (unsigned)g_dnsUpstreamPort);
        g_dev = CreateFileW(NETPEN_USER_PATH, GENERIC_READ | GENERIC_WRITE, 0, NULL,
                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (g_dev == INVALID_HANDLE_VALUE) {
            printf("[wfp] 打开 \\\\.\\NetPen 失败: %lu（需要管理员权限并已加载 NetPen.sys 驱动）\n",
                   GetLastError());
            WSACleanup();
            return 1;
        }
        g_stopEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
        SetConsoleCtrlHandler(CtrlHandler, TRUE);
        if (!PushDriverPolicy(g_rules)) {
            printf("[wfp] 下发策略到驱动失败: %lu（驱动版本可能过旧，需要 NetPen 1.4 / 协议 v2）\n",
                   GetLastError());
            CloseHandle(g_dev);
            WSACleanup();
            return 1;
        }
        if (g_ctlPipe) { HANDLE th = CreateThread(NULL, 0, CtlPipeThread, NULL, 0, NULL); if (th) CloseHandle(th); }

        auto st = std::make_shared<ListenStart>();
        if (!st->ready) { CloseHandle(g_dev); WSACleanup(); return 1; }
        std::thread(ListenerMain, g_wfpTcpPort, st).detach();
        DWORD wr = WaitForSingleObject(st->ready, 5000);
        if (wr != WAIT_OBJECT_0 || !st->ok.load()) {
            printf("[wfp] 无法监听本地 TCP 端口 :%u\n", (unsigned)g_wfpTcpPort);
            CloseHandle(g_dev);
            WSACleanup();
            return 1;
        }

        st.reset();
        std::thread tDns(DnsProxyMain);
        std::thread tStats(StatsThread);
        std::thread tWatch, tTree, tNet, tClient;
        if (g_rulesMode) {
            tWatch = std::thread(RulesWatchThread);
            tTree = std::thread(ProcTreeThread);
        }
        if (g_directBindEnabled.load()) tNet = std::thread(PhysicalIfWatchThread);
        if (g_requireClient) {
            printf("[client] 已启用客户端在线门闩：NetPenApp 客户端未运行（无 alive 心跳）时，命中 proxy 规则的进程不联网（阻断）；客户端启动后自动恢复代理。\n");
            fflush(stdout);
            tClient = std::thread(ClientWatchThread);
        }
        printf("NetPenRelay(WFP) 已启动：上游 SOCKS5 %s:%u%s，策略来源：%s（Ctrl+C 退出）。\n",
               g_socksHost.c_str(), (unsigned)g_socksPort,
               g_socksUser.empty() ? "" : "（用户名/密码认证）",
               g_rulesMode ? "用户态策略表 --rules + WFP" : "仅驱动内联规则");
        fflush(stdout);

        DWORD waitMs = g_runSeconds ? g_runSeconds * 1000u : INFINITE;
        WaitForSingleObject(g_stopEvent, waitMs);
        RequestStop();
        if (tDns.joinable()) tDns.join();
        if (tStats.joinable()) tStats.join();
        if (tWatch.joinable()) tWatch.join();
        if (tTree.joinable()) tTree.join();
        if (tNet.joinable()) tNet.join();
        if (tClient.joinable()) tClient.join();
        IocpStopWorkers();
        if (g_dev != INVALID_HANDLE_VALUE) CloseHandle(g_dev);
        printf("\nWFP 统计: dnsQueries=%llu dnsAllowed=%llu dnsDenied=%llu dnsDirect=%llu dnsFailed=%llu relayConns=%llu domainDenied=%llu domainAsk=%llu\n",
               g_statDnsQueries.load(), g_statDnsAllowed.load(), g_statDnsDenied.load(),
               g_statDnsDirect.load(), g_statDnsFailed.load(), g_statRelayConns.load(),
               g_statDomainDenied.load(), g_statDomainAsk.load());
        std::string proc = FormatProcStats();
        printf("%s", proc.c_str());
        WriteProcStatsFile();
        fflush(stdout);
        WSACleanup();
        return 0;
    }

    if (g_rulesMode) {
        printf("[rules] 纯用户态策略表模式：不打开 \\\\.\\NetPen，不依赖 NetPen 驱动。\n");
    } else {
        g_dev = CreateFileW(NETPEN_USER_PATH, GENERIC_READ | GENERIC_WRITE, 0, NULL,
                            OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (g_dev == INVALID_HANDLE_VALUE) {
            printf("[warn] 打开 \\\\.\\NetPen 失败: %lu —— 驱动未加载或非管理员，所有流量将直通。\n",
                   GetLastError());
        }
    }

    // 两个句柄必须用不同优先级：out 注入的包才能被下一级 loop 句柄看到（WinDivert 按优先级链式分流）。
    // 抓包范围排除 DHCP/DHCPv6（68<->67、546<->547）：这类广播/组播是链路协商，不参与进程分流；
    // 收走再回注会让 Windows 拿不到 IPv4 地址，表现为 169.254.x、没有默认网关、认证页不弹。
    g_handleOut = WinDivertOpen(
        "outbound and !loopback and (tcp or (udp and udp.SrcPort != 68 and udp.DstPort != 67"
        " and udp.SrcPort != 67 and udp.DstPort != 68"
        " and udp.SrcPort != 546 and udp.DstPort != 547"
        " and udp.SrcPort != 547 and udp.DstPort != 546))",
        WINDIVERT_LAYER_NETWORK, 100, 0);
    if (g_handleOut == INVALID_HANDLE_VALUE) {
        printf("WinDivertOpen(out) failed: %lu（是否以管理员运行？WinDivert.dll/WinDivert64.sys 是否在 exe 同目录？）\n",
               GetLastError());
        return 1;
    }
    g_handleLoop = WinDivertOpen("loopback and tcp", WINDIVERT_LAYER_NETWORK, 0, 0);
    if (g_handleLoop == INVALID_HANDLE_VALUE) {
        printf("WinDivertOpen(loop) failed: %lu\n", GetLastError());
        WinDivertClose(g_handleOut);
        return 1;
    }

    g_stopEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    SetConsoleCtrlHandler(CtrlHandler, TRUE);
    if (g_ctlPipe) { HANDLE th = CreateThread(NULL, 0, CtlPipeThread, NULL, 0, NULL); if (th) CloseHandle(th); }

    printf("NetPenRelay 已启动：上游 SOCKS5 %s:%u%s，策略来源：%s（Ctrl+C 退出）。\n",
           g_socksHost.c_str(), (unsigned)g_socksPort,
           g_socksUser.empty() ? "" : "（用户名/密码认证）",
           g_rulesMode ? "用户态策略表 --rules" : "NetPen 驱动");
    if (!g_testExe.empty()) {
        printf("[test] 自测模式：进程 %s 访问目的端口 %u 的 TCP 强制 Proxy → 本机 relay 端口 %u（不查驱动）\n",
               g_testExe.c_str(), (unsigned)g_testDstPort, (unsigned)g_testListenPort);
    }
    if (!g_testBlockExe.empty()) {
        printf("[test] 自测模式：进程 %s 访问目的端口 %u 的 TCP 强制 Block（不查驱动）\n",
               g_testBlockExe.c_str(), (unsigned)g_testBlockDstPort);
    }
    fflush(stdout);

    std::thread tOut(OutThread);
    std::thread tLoop(LoopThread);
    std::thread tClean(CleanupThread);
    std::thread tStats(StatsThread);
    std::thread tWatch;
    std::thread tTree;
    std::thread tNet;
    if (g_rulesMode) {
        tWatch = std::thread(RulesWatchThread);
        tTree = std::thread(ProcTreeThread);
    }
    if (g_directBindEnabled.load()) tNet = std::thread(PhysicalIfWatchThread);
    std::thread tClient;
    if (g_requireClient) {
        printf("[client] 已启用客户端在线门闩：NetPenApp 客户端未运行（无 alive 心跳）时，命中 proxy 规则的进程不联网（阻断）；客户端启动后自动恢复代理。\n");
        fflush(stdout);
        tClient = std::thread(ClientWatchThread);
    }

    DWORD waitMs = g_runSeconds ? g_runSeconds * 1000u : INFINITE;
    WaitForSingleObject(g_stopEvent, waitMs);
    RequestStop();

    tOut.join();
    tLoop.join();
    IocpStopWorkers();
    tClean.join();
    tStats.join();
    if (tWatch.joinable()) tWatch.join();
    if (tTree.joinable()) tTree.join();
    if (tNet.joinable()) tNet.join();
    if (tClient.joinable()) tClient.join();

    WinDivertClose(g_handleOut);
    WinDivertClose(g_handleLoop);
    if (g_dev != INVALID_HANDLE_VALUE) CloseHandle(g_dev);

    printf("\n统计: out=%llu direct=%llu proxy=%llu block=%llu loopRewrite=%llu relayConns=%llu udpDrop=%llu listenFail=%llu domainDenied=%llu domainAsk=%llu directTun=%llu\n",
           g_statOut.load(), g_statDirect.load(), g_statProxy.load(), g_statBlock.load(),
           g_statLoopRewrite.load(), g_statRelayConns.load(), g_statUdpDrop.load(), g_statListenFail.load(),
           g_statDomainDenied.load(), g_statDomainAsk.load(), g_statDirectTun.load());
    std::string proc = FormatProcStats();
    printf("%s", proc.c_str());
    WriteProcStatsFile();
    fflush(stdout);
    WSACleanup();
    return 0;
}

// ---------------------------------------------------------------------------
// 服务模式（--service）：SCM 启动，无控制台，日志重定向到 --log-file
// ---------------------------------------------------------------------------
static SERVICE_STATUS_HANDLE g_ssh = NULL;
static SERVICE_STATUS g_ss;

static DWORD WINAPI SvcCtrlHandler(DWORD ctrl, DWORD evt, LPVOID data, LPVOID ctx)
{
    (void)evt; (void)data; (void)ctx;
    if (ctrl == SERVICE_CONTROL_STOP || ctrl == SERVICE_CONTROL_SHUTDOWN) {
        g_ss.dwCurrentState = SERVICE_STOP_PENDING;
        SetServiceStatus(g_ssh, &g_ss);
        RequestStop();
    }
    return NO_ERROR;
}

static void WINAPI SvcMain(DWORD argc, LPWSTR* argv)
{
    (void)argc; (void)argv;
    g_ssh = RegisterServiceCtrlHandlerExW(L"NetPenRelay", SvcCtrlHandler, NULL);
    if (!g_ssh) return;
    memset(&g_ss, 0, sizeof(g_ss));
    g_ss.dwServiceType = SERVICE_WIN32_OWN_PROCESS;
    g_ss.dwCurrentState = SERVICE_START_PENDING;
    SetServiceStatus(g_ssh, &g_ss);

    if (!g_logFile.empty()) {
        FILE* f1 = NULL;
        FILE* f2 = NULL;
        _wfreopen_s(&f1, Utf8Path(g_logFile).c_str(), L"a", stdout);
        _wfreopen_s(&f2, Utf8Path(g_logFile).c_str(), L"a", stderr);
        setvbuf(stdout, NULL, _IONBF, 0);
    }

    g_ss.dwCurrentState = SERVICE_RUNNING;
    g_ss.dwControlsAccepted = SERVICE_ACCEPT_STOP | SERVICE_ACCEPT_SHUTDOWN;
    SetServiceStatus(g_ssh, &g_ss);

    int rc = RunRelay();

    g_ss.dwCurrentState = SERVICE_STOPPED;
    g_ss.dwControlsAccepted = 0;
    g_ss.dwWin32ExitCode = (rc == 0) ? NO_ERROR : ERROR_SERVICE_SPECIFIC_ERROR;
    g_ss.dwServiceSpecificExitCode = (DWORD)rc;
    SetServiceStatus(g_ssh, &g_ss);
}

static std::vector<unsigned char> BuildTestClientHello(const std::string& host, bool includeSni)
{
    std::vector<unsigned char> body;
    body.push_back(0x03); body.push_back(0x03);
    for (int i = 0; i < 32; ++i) body.push_back(0);
    body.push_back(0);                                  // session id len
    body.push_back(0x00); body.push_back(0x02);         // cipher suites len
    body.push_back(0x13); body.push_back(0x01);
    body.push_back(0x01); body.push_back(0x00);         // compression
    std::vector<unsigned char> exts;
    if (includeSni) {
        std::vector<unsigned char> entry;
        entry.push_back(0x00);                          // name_type = host_name
        entry.push_back((unsigned char)((host.size() >> 8) & 0xFF));
        entry.push_back((unsigned char)(host.size() & 0xFF));
        entry.insert(entry.end(), host.begin(), host.end());
        std::vector<unsigned char> list;
        list.push_back((unsigned char)((entry.size() >> 8) & 0xFF));
        list.push_back((unsigned char)(entry.size() & 0xFF));
        list.insert(list.end(), entry.begin(), entry.end());
        exts.push_back(0x00); exts.push_back(0x00);     // SNI extension
        exts.push_back((unsigned char)((list.size() >> 8) & 0xFF));
        exts.push_back((unsigned char)(list.size() & 0xFF));
        exts.insert(exts.end(), list.begin(), list.end());
    }
    body.push_back((unsigned char)((exts.size() >> 8) & 0xFF));
    body.push_back((unsigned char)(exts.size() & 0xFF));
    body.insert(body.end(), exts.begin(), exts.end());
    std::vector<unsigned char> hs;
    hs.push_back(0x01);                                 // ClientHello
    hs.push_back((unsigned char)((body.size() >> 16) & 0xFF));
    hs.push_back((unsigned char)((body.size() >> 8) & 0xFF));
    hs.push_back((unsigned char)(body.size() & 0xFF));
    hs.insert(hs.end(), body.begin(), body.end());
    return hs;
}

static std::vector<unsigned char> WrapTlsRecord(const unsigned char* data, size_t len)
{
    std::vector<unsigned char> out;
    out.push_back(0x16); out.push_back(0x03); out.push_back(0x01);
    out.push_back((unsigned char)((len >> 8) & 0xFF));
    out.push_back((unsigned char)(len & 0xFF));
    out.insert(out.end(), data, data + len);
    return out;
}

static int RunPolicySelfTest()
{
    int total = 0, fails = 0;
    auto check = [&](bool ok, const char* name) {
        total++;
        if (ok) printf("PASS %s\n", name);
        else { printf("FAIL %s\n", name); fails++; }
    };
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);

    std::vector<Rule> rules;
    DomainPolicyConfig cfg;
    check(ParseRulesContent("app.exe direct\n\"C:\\Program Files\\X Y\\tool.exe\" block\n",
                            "selftest", &rules, &cfg) && rules.size() == 2 &&
          rules[0].action == NetPenActionDirect && rules[1].fullPath &&
          !cfg.enabled && cfg.defaultAction == DomainAllow,
          "legacy rules parse unchanged");
    check(!ParseRulesContent("app.exe proxy 0\n", "selftest", &rules, &cfg),
          "invalid proxy port rejected");
    check(!ParseRulesContent("app.exe proxy 1080\n@unknown x\n", "selftest", &rules, &cfg),
          "unknown directive rejected");
    check(!ParseRulesContent("app.exe proxy 1080\n@domain codex.exe bad*host allow\n", "selftest", &rules, &cfg),
          "invalid domain pattern rejected");

    std::string strict =
        "# NetPen policy selftest\n"
        "codex.exe proxy 1080\n"
        "@default deny\n"
        "@ask-timeout 7\n"
        "@template codex codex.exe\n"
        "@domain codex.exe *.custom.example allow\n"
        "@domain codex.exe api.openai.com deny\n";
    bool ok = ParseRulesContent(strict, "selftest", &rules, &cfg);
    check(ok && rules.size() == 1 && cfg.enabled && cfg.defaultAction == DomainDeny &&
          cfg.askTimeoutSec == 7 && cfg.rules.size() == 16,
          "directives parse and template expands");

    auto eval = [&](const std::string& host) {
        return DecideDomainWithPolicy(cfg, "c:\\apps\\codex.exe", "codex.exe",
                                      "c:\\apps\\codex.exe", "codex.exe", host);
    };
    DomainDecision d = eval("API.ChatGPT.com.");
    check(d.action == DomainAllow && d.rule.find("template:codex") != std::string::npos,
          "template allow matches subdomain case-insensitively");
    check(eval("openai.com").action == DomainAllow, "template allow matches apex");
    check(eval("evil.example.net").action == DomainDeny, "default deny unmatched host");
    DomainDecision dnh = eval("");
    check(dnh.action == DomainDeny && dnh.reason == "no-host", "default deny bare IP/ECH");
    check(eval("api.custom.example").action == DomainAllow, "explicit @domain allow");
    DomainDecision ddeny = eval("api.openai.com");
    check(ddeny.action == DomainDeny && ddeny.rule.find("@domain") == 0,
          "explicit @domain deny overrides template");
    DomainDecision other = DecideDomainWithPolicy(cfg, "c:\\apps\\other.exe", "other.exe",
                                                  "c:\\apps\\other.exe", "other.exe", "api.openai.com");
    check(other.action == DomainDeny && other.rule == "default", "template scoped to its process");

    // This catch-all must not override @default when no domain was found.
    DomainPolicyConfig wild;
    std::vector<Rule> pathRules;
    check(ParseRulesContent("\"C:/测试 路径/App.EXE\" proxy 08080\n@default deny\n@domain * * allow\n",
                            "selftest", &pathRules, &wild) && pathRules.size()==1 &&
          pathRules.front().match=="c:\\测试 路径\\app.exe" && pathRules.front().proxyPort==8080,
          "UTF-8 forward slash paths and decimal ports");
    auto wildcard = [&](const std::string& h) {
        return DecideDomainWithPolicy(wild,"","app.exe","","app.exe",h).action;
    };
    check(wildcard("")==DomainDeny && wildcard("192.0.2.4")==DomainDeny &&
          wildcard("[2001:db8::5]")==DomainDeny, "Missing hosts and IP literals use @default before wildcard");
    check(wildcard("app.example.org")==DomainAllow, "Wildcard still matches a named host");
    check(!ParseRulesContent("app.exe proxy 1080oops", "bad", &pathRules, &wild) &&
          !ParseRulesContent("app.exe block\n@ask-timeout 7x", "bad", &pathRules, &wild) &&
          pathRules.size()==1 && pathRules.front().proxyPort==8080 && wild.defaultAction==DomainDeny,
          "Invalid reload preserves both rule tables");
    check(ParentIsOlder(50000,49999) && ParentIsOlder(50000,50000) &&
          !ParentIsOlder(50000,50001), "Reused parent PID born after child cannot supply a rule");
    check(ParentIsOlder(0,10) && ParentIsOlder(3,0), "Missing process time does not reject valid snapshots");
    std::vector<Rule> tooMany(NETPEN_MAX_RULES+1,pathRules.front());
    check(!FitsDriverPolicy(tooMany), "Driver limit checked before any policy is published");
    tooMany.resize(1);
    tooMany[0].fullPath=false;
    tooMany[0].match.assign(NETPEN_MAX_IMAGE_NAME,'x');
    check(!FitsDriverPolicy(tooMany), "Driver field overflow rejected, not truncated");
    check(WideToUtf8(Utf8Path("测试 / non-BMP 🚀").c_str())=="测试 / non-BMP 🚀", "Unicode paths use a lossless round trip");
    {
        std::string longName;
        for(int i=0;i<210;++i) longName += "测";
        longName += ".exe";
        g_procStats[longName].bytesDown=4294967297ULL;
        std::string stats = FormatProcStatsJson();
        check(stats.find(longName)!=stats.npos && stats.find("\"downBytes\":4294967297}]}")!=stats.npos,
              "Long UTF-8 process name and 64-bit counter survive JSON serialization");
        g_procStats.clear();
    }

    // 进程树继承：子进程未单独命中规则时，继承最近祖先的规则。
    std::vector<Rule> treeRules;
    Rule rCodex; rCodex.match = "codex.exe"; rCodex.action = NetPenActionProxy; rCodex.proxyPort = 1080;
    Rule rCurl; rCurl.match = "curl.exe"; rCurl.action = NetPenActionDirect;
    treeRules.push_back(rCodex); treeRules.push_back(rCurl);
    std::vector<ChainNode> chain;
    ChainNode nSelf; nSelf.pid = 300; nSelf.base = "node.exe"; nSelf.full = "c:\\node\\node.exe";
    ChainNode nParent; nParent.pid = 200; nParent.base = "codex.exe"; nParent.full = "c:\\apps\\codex.exe";
    chain.push_back(nSelf); chain.push_back(nParent);
    Rule hit; size_t idx = 99;
    check(MatchRuleInChain(treeRules, chain, &hit, &idx) && idx == 1 &&
          hit.match == "codex.exe" && hit.proxyPort == 1080,
          "child process inherits ancestor rule");
    chain.clear();
    ChainNode nCurl; nCurl.pid = 301; nCurl.base = "curl.exe"; nCurl.full = "c:\\tools\\curl.exe";
    chain.push_back(nCurl); chain.push_back(nSelf); chain.push_back(nParent);
    check(MatchRuleInChain(treeRules, chain, &hit, &idx) && idx == 0 &&
          hit.action == NetPenActionDirect,
          "explicit child rule wins over inherited rule");

    // TLS SNI：单 record、跨 TLS record、跨 TCP 分段与无 SNI（ECH 场景）。
    std::vector<unsigned char> hs = BuildTestClientHello("api.openai.com", true);
    std::vector<unsigned char> rec = WrapTlsRecord(hs.data(), hs.size());
    std::string host;
    check(SniffHostBuffer(rec, &host) == HOST_FOUND && host == "api.openai.com",
          "TLS SNI single record");
    size_t cut = hs.size() / 2;
    std::vector<unsigned char> recA = WrapTlsRecord(hs.data(), cut);
    std::vector<unsigned char> recB = WrapTlsRecord(hs.data() + cut, hs.size() - cut);
    std::vector<unsigned char> twoRecs = recA;
    twoRecs.insert(twoRecs.end(), recB.begin(), recB.end());
    check(SniffHostBuffer(twoRecs, &host) == HOST_FOUND && host == "api.openai.com",
          "TLS SNI split across TLS records");
    std::vector<unsigned char> part(rec.begin(), rec.begin() + 20);
    HostParseState st1 = SniffHostBuffer(part, &host);
    part.insert(part.end(), rec.begin() + 20, rec.end());
    HostParseState st2 = SniffHostBuffer(part, &host);
    check(st1 == HOST_NEED_MORE && st2 == HOST_FOUND && host == "api.openai.com",
          "TLS SNI split across TCP segments");
    std::vector<unsigned char> noSniHs = BuildTestClientHello("api.openai.com", false);
    std::vector<unsigned char> noSniRec = WrapTlsRecord(noSniHs.data(), noSniHs.size());
    check(SniffHostBuffer(noSniRec, &host) == HOST_NONE, "TLS without SNI is host-none (ECH)");

    // HTTP Host 跨分段
    std::string h1 = "GET / HTTP/1.1\r\nHo";
    std::vector<unsigned char> hb(h1.begin(), h1.end());
    HostParseState hs1 = SniffHostBuffer(hb, &host);
    std::string h2 = "st: Example.COM:8080\r\nUser-Agent: x\r\n\r\n";
    hb.insert(hb.end(), h2.begin(), h2.end());
    HostParseState hs2 = SniffHostBuffer(hb, &host);
    check(hs1 == HOST_NEED_MORE && hs2 == HOST_FOUND && host == "example.com",
          "HTTP Host split across TCP segments");

    // 审计 JSON 字段与转义
    Redirect rd;
    rd.pid = 1234; rd.sessionRoot = 1000; rd.sessionExe = "codex.exe"; rd.exe = "node.exe";
    rd.origPort = 443;
    std::string line = BuildAuditLine(rd, "api.openai.com", "allow", "@domain codex.exe *.openai.com allow",
                                      "ok", 12, 34, 56, 1700000000000ull);
    check(line.find("\"session\":\"1000\"") != std::string::npos &&
          line.find("\"pid\":1234") != std::string::npos &&
          line.find("\"host\":\"api.openai.com\"") != std::string::npos &&
          line.find("\"upBytes\":12") != std::string::npos &&
          line.find("\"downBytes\":34") != std::string::npos &&
          line.find("\"durationMs\":56") != std::string::npos &&
          line.find("\"ts_ms\":1700000000000") != std::string::npos &&
          line.find('\n') == std::string::npos, "audit JSONL fields");
    check(JsonEscape("a\"b\\c\n") == "a\\\"b\\\\c\\n", "audit JSON escaping");

    // DNS 报文解析 / 错误应答构造（NXDOMAIN / SERVFAIL）
    {
        unsigned char q[64];
        size_t n = 0;
        memset(q, 0, sizeof(q));
        q[0] = 0x12; q[1] = 0x34; q[2] = 0x01; q[3] = 0x00;   // ID=0x1234 RD=1
        q[4] = 0x00; q[5] = 0x01;                              // QDCOUNT=1
        n = 12;
        const char* labels[3] = { "Api", "OpenAI", "COM" };
        for (int i = 0; i < 3; ++i) {
            size_t l = strlen(labels[i]);
            q[n++] = (unsigned char)l;
            memcpy(q + n, labels[i], l);
            n += l;
        }
        q[n++] = 0;
        q[n++] = 0x00; q[n++] = 0x01;                          // QTYPE A
        q[n++] = 0x00; q[n++] = 0x01;                          // QCLASS IN
        std::string dn;
        UINT16 qt = 0;
        size_t qend = 0;
        bool parsed = ParseDnsQuestion(q, n, &dn, &qt, &qend);
        check(parsed && dn == "api.openai.com" && qt == 1 && qend == n,
              "DNS question parse lowercases qname");
        std::vector<unsigned char> nx = BuildDnsError(q, n, qend, 3);
        check(nx.size() == n && (nx[2] & 0x80) && (nx[3] & 0x83) == 0x83 &&
              nx[0] == 0x12 && nx[1] == 0x34 && nx[6] == 0 && nx[7] == 0 &&
              memcmp(nx.data() + 12, q + 12, qend - 12) == 0,
              "DNS NXDOMAIN response header/question");
        std::vector<unsigned char> sf = BuildDnsError(q, n, qend, 2);
        check(sf.size() == n && (sf[3] & 0x0F) == 2, "DNS SERVFAIL rcode");
        check(!ParseDnsQuestion(q, 10, &dn, &qt, &qend), "DNS truncated packet rejected");
    }

    // IOCP 异步数据面回环测试（本地经 pump 双向转发 echo）
    check(IocpLoopbackSelfTest(), "IOCP async bidirectional loopback");

    IocpStopWorkers();
    printf("SELFTEST %d total, %d failed\n", total, fails);
    WSACleanup();
    return fails ? 1 : 0;
}

static void PrintUsage()
{
    printf("NetPenRelay — NetPen 包级转发器（WinDivert）\n"
           "用法: NetPenRelay.exe [--socks5 host:port] [--socks5-user U --socks5-pass P]\n"
           "                     [--rules FILE] [--stats-file FILE] [--audit-file FILE]\n"
           "                     [--audit-max-mb N] [--audit-keep N] [--no-direct-bind]\n"
           "                     [--verbose] [--run-seconds N] [--ctl-pipe] [--service --log-file FILE]\n"
           "                     [--test-proxy-exe NAME --test-proxy-dst PORT --test-proxy-listen PORT]\n"
           "                     [--test-block-exe NAME --test-block-dst PORT] [--selftest-policy]\n"
           "  --socks5         上游 SOCKS5 代理，默认 127.0.0.1:1080\n"
           "  --socks5-user/--socks5-pass  上游 SOCKS5 用户名/密码（RFC 1929）；不给则只走无认证\n"
           "  --rules FILE     纯用户态策略表（不依赖 NetPen 驱动）：每行 <exe名或完整路径> (proxy 端口 | block | direct)\n"
           "  --wfp-redirect   WFP 驱动重定向模式：需管理员并已加载 NetPen.sys（协议 v2）；跳过 WinDivert，\n"
           "                   由内核把 proxy 规则进程的 TCP 重定向到 --wfp-port、UDP 53 重定向到 --wfp-dns-port\n"
           "  --wfp-port N     WFP 模式本地 TCP 重定向监听端口（默认 10800）\n"
           "  --wfp-dns-port N WFP 模式内置 DNS 代理 UDP 端口（默认 5353）\n"
           "  --dns-upstream H:P  内置 DNS 上游（默认 1.1.1.1:53）\n"
           "                   # 开头为注释；路径含空格用双引号；先匹配到哪条用哪条；未命中 = direct；\n"
           "                   支持进程树继承（子进程继承父进程规则）与 @ 指令：\n"
           "                   @default allow|deny|ask|direct；@ask-timeout 秒；\n"
           "                   @template codex|claude|cursor <exe|*>；\n"
           "                   @domain <exe|*> <domain|*.domain> allow|deny|ask|direct\n"
           "                   Proxy/Block 进程的 UDP 包直接丢弃（不转发）。规则文件变更会在约 2 秒内自动热加载。\n"
           "  --audit-file FILE    连接审计日志（JSONL）；按大小轮转，默认 10MB × 3 份\n"
           "  --audit-max-mb N     单份审计日志上限（MB，默认 10）\n"
           "  --audit-keep N       轮转保留份数（默认 3）\n"
           "  --no-direct-bind     禁用域名 direct 规则的物理网卡绑定（默认绑定，绕过 TUN）\n"
           "  --check-rules FILE   仅检查本地规则文件并退出，不启动服务或驱动\n"
           "  --selftest-policy    运行域名策略/增量嗅探/进程树/审计自测并退出（无需管理员）\n"
           "  --stats-file FILE    每 5 秒写一次按进程统计（JSON），退出时再写一次\n"
           "  --ctl-pipe       打开控制管道 \\\\.\\pipe\\NetPenRelayCtl（命令: stats / reload / stop / alive / bye）\n"
           "  --require-client 客户端在线门闩（fail-closed）：--ctl-pipe 的 alive 心跳超过 12 秒没更新（NetPenApp 没开/被杀）\n"
           "                   时，命中 proxy 规则的进程改为 Block（断网）；客户端心跳恢复后自动回到代理。--service 默认启用。\n"
           "  --service        以 Windows 服务方式运行（SCM）；--log-file 指定日志（追加写入）；默认启用 --ctl-pipe 和 --require-client\n"
           "  --verbose        打印每个被代理连接等调试信息\n"
           "  --run-seconds N  运行 N 秒后自动退出（冒烟自测用）\n"
           "  自测模式（不查驱动）：NAME 进程访问 PORT 的 TCP 强制按 Proxy（并本地 relay 监听）或 Block 处理。\n");
}

int wmain(int argc, wchar_t** command)
{
    std::vector<std::string> args;
    for (int i = 0; i < argc; ++i) args.push_back(WideToUtf8(command[i]));
    std::vector<const char*> argv;
    for (const auto& arg : args) argv.push_back(arg.c_str());
    // Validation is an exclusive offline mode. It never falls through to RunRelay.
    if (argc >= 2 && args[1] == "--check-rules") {
        if (argc != 3) { printf("Usage: NetPenRelay --check-rules FILE\n"); return 2; }
        std::vector<Rule> candidate;
        DomainPolicyConfig policy;
        return LoadRules(args[2], &candidate, &policy) ? 0 : 1;
    }
    for (int i = 1; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--verbose" || a == "-v") g_verbose = true;
        else if (a == "--run-seconds" && i + 1 < argc) {
            const auto& token = args[++i];
            if (token == "0") g_runSeconds = 0;
            else if (!np_rules::Number(token, 7, 4294967, &g_runSeconds)) {
                printf("运行秒数应为 0–4294967。\n"); return 1;
            }
        } else if (a == "--socks5" && i + 1 < argc) {
            if (!np_options::Endpoint(args[++i], g_socksHost, g_socksPort)) {
                printf("上游代理地址或端口无效。\n"); return 1;
            }
        } else if ((a == "--wfp-port" || a == "--wfp-dns-port" || a == "--test-proxy-dst" ||
                    a == "--test-proxy-listen" || a == "--test-block-dst") && i + 1 < argc) {
            unsigned port = 0;
            if (!np_rules::Number(args[++i], 5, 65535, &port)) {
                printf("%s 端口应为 1–65535。\n", a.c_str()); return 1;
            }
            UINT16& target = a == "--wfp-port" ? g_wfpTcpPort : a == "--wfp-dns-port" ? g_wfpDnsPort :
                             a == "--test-proxy-dst" ? g_testDstPort :
                             a == "--test-proxy-listen" ? g_testListenPort : g_testBlockDstPort;
            target = (UINT16)port;
        } else if (a == "--socks5-user" && i + 1 < argc) { g_socksUser = argv[++i]; }
        else if (a == "--socks5-pass" && i + 1 < argc) { g_socksPass = argv[++i]; }
        else if (a == "--stats-file" && i + 1 < argc) { g_statsFile = argv[++i]; }
        else if (a == "--audit-file" && i + 1 < argc) { g_auditFile = argv[++i]; }
        else if (a == "--audit-max-mb" && i + 1 < argc) {
            unsigned mb = 0;
            if (!np_rules::Number(args[++i], 4, 1024, &mb)) {
                printf("审计日志大小应为 1–1024 MB。\n"); return 1;
            }
            g_auditMaxBytes = mb * 1024ull * 1024ull;
        } else if (a == "--audit-keep" && i + 1 < argc) {
            unsigned k = 0;
            if (!np_rules::Number(args[++i], 2, 20, &k)) {
                printf("审计日志保留份数应为 1–20。\n"); return 1;
            }
            g_auditKeep = (int)k;
        } else if (a == "--no-direct-bind") { g_directBindEnabled = false; }
        else if (a == "--selftest-policy") { return RunPolicySelfTest(); }
        else if (a == "--log-file" && i + 1 < argc) { g_logFile = argv[++i]; }
        else if (a == "--ctl-pipe") g_ctlPipe = true;
        else if (a == "--require-client") g_requireClient = true;
        else if (a == "--service") g_serviceMode = true;
        else if (a == "--test-proxy-exe" && i + 1 < argc) { g_testExe = argv[++i];
            std::transform(g_testExe.begin(), g_testExe.end(), g_testExe.begin(),
                           [](unsigned char c) { return (char)tolower(c); });
        } else if (a == "--test-block-exe" && i + 1 < argc) { g_testBlockExe = argv[++i];
            std::transform(g_testBlockExe.begin(), g_testBlockExe.end(), g_testBlockExe.begin(),
                           [](unsigned char c) { return (char)tolower(c); });
        } else if (a == "--rules" && i + 1 < argc) { g_rulesMode = true; g_rulesPath = argv[++i]; }
        else if (a == "--wfp-redirect") { g_wfpRedirect = true; }
        else if (a == "--dns-upstream" && i + 1 < argc) {
            if (!np_options::Endpoint(args[++i], g_dnsUpstreamHost, g_dnsUpstreamPort, false)) {
                printf("DNS 上游需填写 IPv4 地址或主机名和端口。\n"); return 1;
            }
        }
        else if (a == "--help" || a == "-h") { PrintUsage(); return 0; }
        else { printf("未知参数: %s\n", a.c_str()); PrintUsage(); return 1; }
    }
    if (!g_testExe.empty() != (g_testDstPort != 0)) {
        printf("--test-proxy-exe 与 --test-proxy-dst 必须成对给出\n");
        return 1;
    }
    if (!g_testExe.empty() && g_testListenPort == 0) {
        printf("--test-proxy-exe 需同时给出 --test-proxy-listen\n");
        return 1;
    }
    if (!g_testBlockExe.empty() != (g_testBlockDstPort != 0)) {
        printf("--test-block-exe 与 --test-block-dst 必须成对给出\n");
        return 1;
    }
    if (g_rulesMode && (!g_testExe.empty() || !g_testBlockExe.empty())) {
        printf("--rules 与 --test-proxy-*/--test-block-* 不能同时使用\n");
        return 1;
    }
    std::string authError;
    if (!np_options::Credentials(g_socksUser, g_socksPass, &authError)) {
        printf("%s\n", authError.c_str()); return 1;
    }

    if (g_serviceMode) {
        g_ctlPipe = true;       // 服务模式默认打开控制管道，供托盘使用
        g_requireClient = true; // 服务模式默认启用客户端在线门闩：NetPenApp 没开 → proxy 规则进程断网
        SERVICE_TABLE_ENTRYW table[] = {
            { (LPWSTR)L"NetPenRelay", SvcMain },
            { NULL, NULL }
        };
        if (!StartServiceCtrlDispatcherW(table)) {
            // 不是由 SCM 启动（比如命令行直接加 --service）：退回前台运行，便于调试
            printf("StartServiceCtrlDispatcher failed: %lu（未由服务管理器启动，转前台运行）\n", GetLastError());
            return RunRelay();
        }
        return 0;
    }
    return RunRelay();
}