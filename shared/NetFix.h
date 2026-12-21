#pragma once
// NetFix.h — NetPen「修复网络」共用实现（桌面端 NetPenApp 与 Web 控制台 NetPenUI 共用）
//
// 背景：旧版 relay 的 WinDivert 抓包范围是 outbound 的全部 TCP/UDP，DHCP（UDP 68→67，
// 源 0.0.0.0 / 目的 255.255.255.255）也会被收走再回注，网卡因此拿不到 IPv4 地址
// （停在 169.254.x，没有默认网关）；Windows 的网络连通性探测走不出去，校园网 / 酒店的
// 认证页也就永远不会弹。新版 relay 已把 DHCP/DHCPv6 排除在抓包之外；这个模块用于一键
// 修复已经卡住的状态（或其它原因导致的租约丢失）：
//   临时停掉 NetPenRelay → 对已连接网卡 ipconfig /release + /renew → 恢复服务 →
//   探测 http://www.msftconnecttest.com/connecttest.txt 是否被重定向到认证页。
//
// 包含方需提供（在使用本头文件之前先定义或声明）：
//   static std::string GetServiceState();
//   static bool StartServiceByName(std::string* msg);
//   static bool StopServiceByName(std::string* msg);

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <iphlpapi.h>
#include <winhttp.h>
#include <string>
#include <vector>

#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "iphlpapi.lib")

namespace netfix {

inline std::wstring Lower(std::wstring s)
{
    for (auto& c : s) if (c >= L'A' && c <= L'Z') c = (wchar_t)(c - L'A' + L'a');
    return s;
}

// 运行控制台程序（隐藏窗口），限时收集输出。返回是否在超时前正常退出。
inline bool RunHiddenCapture(const std::wstring& cmdLine, DWORD timeoutMs, std::string* out)
{
    if (out) out->clear();
    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE rd = NULL, wr = NULL;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return false;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    si.hStdOutput = wr;
    si.hStdError = wr;
    si.wShowWindow = SW_HIDE;
    PROCESS_INFORMATION pi{};
    std::wstring cmd = cmdLine;
    const BOOL ok = CreateProcessW(NULL, cmd.data(), NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    CloseHandle(wr);
    if (!ok) { CloseHandle(rd); return false; }
    std::string text;
    char buf[4096];
    const ULONGLONG deadline = GetTickCount64() + timeoutMs;
    bool finished = false;
    auto drain = [&]() {
        for (;;) {
            DWORD avail = 0;
            if (!PeekNamedPipe(rd, NULL, 0, NULL, &avail, NULL) || avail == 0) break;
            DWORD n = 0;
            const DWORD want = avail < (DWORD)sizeof(buf) ? avail : (DWORD)sizeof(buf);
            if (!ReadFile(rd, buf, want, &n, NULL) || n == 0) break;
            text.append(buf, n);
        }
    };
    for (;;) {
        drain();
        if (WaitForSingleObject(pi.hProcess, 50) == WAIT_OBJECT_0) { finished = true; break; }
        if (GetTickCount64() >= deadline) { TerminateProcess(pi.hProcess, 1); WaitForSingleObject(pi.hProcess, 2000); break; }
    }
    drain();
    CloseHandle(rd);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    if (out) *out = text;
    return finished;
}

struct LanAdapter {
    std::wstring name;       // FriendlyName，直接传给 ipconfig
    std::wstring ip;         // 第一个 IPv4 地址（若有）
    std::wstring gateway;    // IPv4 默认网关（若有）
    bool apipa = false;      // 169.254.0.0/16 链路本地地址
};

inline std::wstring Ipv4Text(DWORD addr)
{
    wchar_t b[32];
    swprintf_s(b, L"%u.%u.%u.%u", addr & 0xff, (addr >> 8) & 0xff, (addr >> 16) & 0xff, (addr >> 24) & 0xff);
    return b;
}

// 列出已连接的物理网卡（跳过回环、隧道、加速器 TUN、虚拟机虚拟网卡等）
inline std::vector<LanAdapter> ListLanAdapters()
{
    std::vector<LanAdapter> out;
    ULONG sz = 0;
    const ULONG flags = GAA_FLAG_INCLUDE_GATEWAYS | GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
    if (GetAdaptersAddresses(AF_INET, flags, NULL, NULL, &sz) != ERROR_BUFFER_OVERFLOW || sz == 0) return out;
    std::vector<char> arena(sz);
    PIP_ADAPTER_ADDRESSES aa = (PIP_ADAPTER_ADDRESSES)arena.data();
    if (GetAdaptersAddresses(AF_INET, flags, NULL, aa, &sz) != NO_ERROR) return out;
    for (; aa; aa = aa->Next) {
        if (aa->OperStatus != IfOperStatusUp) continue;
        if (aa->IfType == IF_TYPE_SOFTWARE_LOOPBACK || aa->IfType == IF_TYPE_TUNNEL) continue;
        const std::wstring desc = aa->Description ? aa->Description : L"";
        const std::wstring name = aa->FriendlyName ? aa->FriendlyName : L"";
        if (name.empty() || name.find(L'"') != std::wstring::npos) continue;
        const std::wstring low = Lower(desc + L" " + name);
        if (low.find(L"tailscale") != std::wstring::npos || low.find(L"wintun") != std::wstring::npos ||
            low.find(L"tap-windows") != std::wstring::npos || low.find(L"virtualbox") != std::wstring::npos ||
            low.find(L"vmware") != std::wstring::npos || low.find(L"hyper-v") != std::wstring::npos ||
            low.find(L"loopback") != std::wstring::npos || low.find(L"npcap") != std::wstring::npos)
            continue;
        LanAdapter a;
        a.name = name;
        for (auto ua = aa->FirstUnicastAddress; ua; ua = ua->Next) {
            if (!ua->Address.lpSockaddr || ua->Address.lpSockaddr->sa_family != AF_INET) continue;
            const DWORD addr = ((sockaddr_in*)ua->Address.lpSockaddr)->sin_addr.S_un.S_addr;
            if (a.ip.empty()) a.ip = Ipv4Text(addr);
            if ((addr & 0xffffu) == 0xFEA9u) a.apipa = true;   // 169.254.0.0/16
        }
        for (auto gw = aa->FirstGatewayAddress; gw; gw = gw->Next) {
            if (!gw->Address.lpSockaddr || gw->Address.lpSockaddr->sa_family != AF_INET) continue;
            const DWORD addr = ((sockaddr_in*)gw->Address.lpSockaddr)->sin_addr.S_un.S_addr;
            if (addr != 0) a.gateway = Ipv4Text(addr);
        }
        out.push_back(a);
    }
    return out;
}

// 判断 302 的 Location 是否像真正的校园网/网关登录页。
// 网关有时会把探测请求重定向到 http://www.msftconnecttest.com/redirect 这类微软页面，
// 它最终只会跳到 msn，不是登录页，不能直接拿去给浏览器打开。
inline bool LooksLikePortalUrl(const std::wstring& url)
{
    const std::wstring low = Lower(url);
    size_t p = std::wstring::npos;
    if (low.rfind(L"http://", 0) == 0) p = 7;
    else if (low.rfind(L"https://", 0) == 0) p = 8;
    if (p == std::wstring::npos) return false;
    std::wstring host = low.substr(p);
    const size_t slash = host.find_first_of(L"/?#");
    if (slash != std::wstring::npos) host = host.substr(0, slash);
    const size_t at = host.rfind(L'@');
    if (at != std::wstring::npos) host = host.substr(at + 1);
    const size_t colon = host.find(L':');
    if (colon != std::wstring::npos) host = host.substr(0, colon);
    if (host.empty()) return false;
    auto endsWith = [&](const wchar_t* suffix) {
        const size_t n = wcslen(suffix);
        return host.size() >= n && host.compare(host.size() - n, n, suffix) == 0;
    };
    if (endsWith(L"msftconnecttest.com") || endsWith(L"msftncsi.com") || endsWith(L"microsoft.com") ||
        endsWith(L"msn.com") || endsWith(L"msn.cn") || endsWith(L"bing.com") || endsWith(L"bing.com.cn") ||
        endsWith(L"windows.com") || endsWith(L"office.com"))
        return false;
    return true;
}

// 返回 0 = 外网正常；1 = 被网关重定向到可打开的认证页（*portal 为跳转地址）；
// 2 = 疑似需要网页认证但没有可用的登录页地址；-1 = 探测失败
inline int ProbeCaptivePortal(std::wstring* portal)
{
    portal->clear();
    HINTERNET ses = WinHttpOpen(L"NetPen-NetFix/1.0", WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!ses) return -1;
    DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_NEVER;
    WinHttpSetOption(ses, WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy));
    WinHttpSetTimeouts(ses, 4000, 4000, 5000, 5000);
    int result = -1;
    HINTERNET con = WinHttpConnect(ses, L"www.msftconnecttest.com", INTERNET_DEFAULT_HTTP_PORT, 0);
    if (con) {
        HINTERNET req = WinHttpOpenRequest(con, L"GET", L"/connecttest.txt", NULL, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0);
        if (req && WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) && WinHttpReceiveResponse(req, NULL)) {
            DWORD status = 0, sl = sizeof(status);
            if (WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &sl, WINHTTP_NO_HEADER_INDEX)) {
                if (status >= 300 && status < 400) {
                    wchar_t loc[2048] = L"";
                    DWORD ll = sizeof(loc);
                    if (WinHttpQueryHeaders(req, WINHTTP_QUERY_LOCATION, WINHTTP_HEADER_NAME_BY_INDEX, loc, &ll, WINHTTP_NO_HEADER_INDEX) && loc[0] && LooksLikePortalUrl(loc)) {
                        *portal = loc;
                        result = 1;
                    } else {
                        result = 2;   // 被重定向了，但目标不是登录页（例如 msftconnecttest.com/redirect → msn）
                    }
                } else if (status >= 200 && status < 300) {
                    std::string body;
                    char chunk[256];
                    for (;;) {
                        DWORD got = 0;
                        if (!WinHttpReadData(req, chunk, sizeof(chunk), &got) || got == 0) break;
                        body.append(chunk, got);
                        if (body.size() > 4096) break;
                    }
                    if (body.find("Microsoft Connect Test") != std::string::npos) result = 0;
                    else result = 2;   // 200 但不是微软探测文本，多半是网关直接回了登录页 HTML
                }
            }
        }
        if (req) WinHttpCloseHandle(req);
        WinHttpCloseHandle(con);
    }
    WinHttpCloseHandle(ses);
    return result;
}

// 执行修复。返回 *note（给用户看的完整说明）；*portal 为探测到的认证页地址（未探测到为空）。
// 返回 true：网卡已有有效 IPv4（或本来就正常）。
inline bool Run(std::wstring* note, std::wstring* portal)
{
    if (portal) portal->clear();
    wchar_t sys[MAX_PATH] = L"";
    GetSystemDirectoryW(sys, MAX_PATH);
    const std::wstring ipconfig = std::wstring(sys) + L"\\ipconfig.exe";

    const std::vector<LanAdapter> before = ListLanAdapters();
    std::vector<LanAdapter> broken;      // 需要重新获取 DHCP 的网卡（169.254.x / 无地址 / 无网关）
    for (const auto& a : before)
        if (a.apipa || a.ip.empty() || a.gateway.empty()) broken.push_back(a);

    auto describe = [](const std::vector<LanAdapter>& list) {
        std::wstring s;
        for (const auto& a : list) {
            if (!s.empty()) s += L"；";
            s += a.name + L"：" + (a.ip.empty() ? std::wstring(L"无地址") : a.ip);
            if (!a.gateway.empty()) s += L"，网关 " + a.gateway;
        }
        return s;
    };
    auto probeAndAppend = [&](std::wstring& text) {
        std::wstring url;
        const int probe = ProbeCaptivePortal(&url);
        if (probe == 1) {
            text += L"检测到需要网页认证，已打开认证页。";
            if (portal) *portal = url;
        } else if (probe == 2) {
            text += L"检测到可能需要网页认证，已打开浏览器；若没有出现登录页，请在浏览器里访问任意 http 网址触发跳转。";
            if (portal) *portal = L"http://connect.rom.miui.com/generate_204";
        } else if (probe == 0) {
            text += L"外网已连通，无需认证。";
        } else {
            text += L"尚未确认外网连通，可打开浏览器访问 http://connect.rom.miui.com/generate_204 查看是否会跳到认证页。";
        }
    };

    if (before.empty()) {
        if (note) *note = L"没有找到已连接的网卡，请先连接 Wi‑Fi 或网线后重试。";
        return false;
    }
    // 所有网卡都已有有效地址：不重置 DHCP（避免打断已认证的校园网会话），只检查是否需要网页认证
    if (broken.empty()) {
        std::wstring text = L"网络正常（" + describe(before) + L"），无需重置 DHCP。";
        probeAndAppend(text);
        if (note) *note = text;
        return true;
    }

    // 1) 临时停掉 relay：避免过滤链路再次干扰 DHCP 协商
    const bool wasRunning = (GetServiceState() == "Running");
    bool stopped = !wasRunning;
    if (wasRunning) {
        std::string m;
        StopServiceByName(&m);
        for (int i = 0; i < 120; ++i) {          // 最多等 12 秒
            if (GetServiceState() == "Stopped") { stopped = true; break; }
            Sleep(100);
        }
    }

    // 2) 只对异常的网卡重新获取 DHCP 租约
    for (const auto& a : broken) {
        const std::wstring q = L"\"" + a.name + L"\"";
        std::string out;
        RunHiddenCapture(ipconfig + L" /release " + q, 8000, &out);
        RunHiddenCapture(ipconfig + L" /renew " + q, 25000, &out);
    }

    // 3) 恢复服务
    bool restarted = !wasRunning;
    if (wasRunning && stopped) {
        std::string m;
        restarted = StartServiceByName(&m);
    }

    // 4) 检查刚才处理的网卡是否拿到了有效地址
    const std::vector<LanAdapter> after = ListLanAdapters();
    std::wstring got;
    for (const auto& a : after) {
        bool target = false;
        for (const auto& b : broken) if (b.name == a.name) target = true;
        if (!target || a.apipa || a.ip.empty()) continue;
        got = a.name + L"：" + a.ip + (a.gateway.empty() ? L"" : L"，网关 " + a.gateway);
        if (!a.gateway.empty()) break;
    }

    std::wstring text;
    if (got.empty()) {
        text = L"修复失败：仍未能通过 DHCP 获得有效 IPv4 地址（仍是 169.254.x）。请检查 Wi‑Fi 连接后重试。";
    } else {
        text = L"网络已修复，" + got + L"。";
        if (wasRunning && !stopped) text += L"（NetPenRelay 未能停止，请确认以管理员身份运行）";
    }
    if (wasRunning && stopped && !restarted) text += L"NetPenRelay 未能重新启动，请在「服务设置」中手动启动。";

    if (!got.empty()) probeAndAppend(text);
    if (note) *note = text;
    return !got.empty();
}

} // namespace netfix
