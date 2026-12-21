// NetPenApp.cpp — NetPen 原生 Win32 可视化控制台（不依赖浏览器 / 不监听端口）
// 功能与 NetPenUI.exe 对齐：服务安装/启停/卸载、规则表编辑+热加载、按进程实时统计、relay 日志。
// 编译：cl /MT /utf-8 /EHsc /std:c++17 /DUNICODE /D_UNICODE NetPenApp.cpp /link /SUBSYSTEM:WINDOWS comctl32.lib advapi32.lib user32.lib gdi32.lib shell32.lib

#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <objbase.h>
#include <iphlpapi.h>
#include <winhttp.h>
#include <tlhelp32.h>
#include <sddl.h>
#include <string>
#include <vector>
#include <map>
#include <mutex>
#include <thread>
#include <algorithm>
#include <cstdio>
#include <cstring>

#pragma comment(lib, "comctl32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "iphlpapi.lib")
#pragma comment(lib, "winhttp.lib")
#pragma comment(linker, "\"/manifestdependency:type='win32' name='Microsoft.Windows.Common-Controls' version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")

static const wchar_t* kPipeName = L"\\\\.\\pipe\\NetPenRelayCtl";
static const wchar_t* kSvcName = L"NetPenRelay";
// ask 确认管道：桌面端为服务端，Relay 为客户端；测试可替换这些变量。
static std::wstring g_askPipeName = L"\\\\.\\pipe\\NetPenPrompt";
static std::wstring g_askClientExePath;   // 空 = NetPenApp 同目录的 NetPenRelay.exe
static int (*g_askDialogHook)(const std::wstring&, unsigned long, const std::wstring&,
                              const std::wstring&, int) = nullptr;
static HANDLE g_askStopEvent = NULL;
static HANDLE g_askThread = NULL;
static std::wstring g_dataDir = L"C:\\ProgramData\\NetPen";
static std::wstring g_rulesPath, g_logPath, g_statsPath, g_exeDir;

enum {
    IDC_BTN_START = 101, IDC_BTN_STOP, IDC_BTN_UNINSTALL, IDC_BTN_RELOAD, IDC_BTN_INSTALL,
    IDC_EDIT_SOCKS, IDC_EDIT_USER, IDC_EDIT_PASS,
    IDC_EDIT_RULES, IDC_LIST_STATS, IDC_EDIT_LOG, IDC_STATIC_STATUS, IDC_STATIC_RULESPATH, IDC_BTN_SAVE,
    IDC_LBL_SOCKS, IDC_LBL_USER, IDC_LBL_PASS, IDC_LBL_RULES, IDC_LBL_STATS, IDC_LBL_LOG,
    IDC_COMBO_POLICY, IDC_EDIT_DPORT, IDC_LBL_POLICY, IDC_LBL_DPORT, IDC_CHK_AUTOKILLPROXY, IDC_BTN_ZYM,
    IDC_EDIT_SEARCH, IDC_BTN_SEARCH, IDC_LIST_SEARCH, IDC_LBL_SEARCH,
    IDC_CHK_AUTOSTART,
    IDC_CHK_AUTOEXT,
    IDC_BTN_ACCEL,
    IDC_BTN_NETFIX,
    IDC_TAB = 201
};
#define WM_APP_REFRESH (WM_APP + 1)
#define WM_APP_AUTO (WM_APP + 2)
#define WM_APP_ZYM (WM_APP + 3)
#define WM_APP_SEARCH (WM_APP + 4)
#define WM_APP_NETFIX (WM_APP + 5)

static HFONT g_font = NULL;
static HFONT g_mono = NULL;
static std::string g_lastLog;
static volatile LONG g_refreshing = 0;
static std::wstring g_autoNote;          // 自动检测/自愈状态，追加显示在状态栏
static volatile LONG g_autoBusy = 0;
static volatile LONG g_manualSocks = 0;  // 用户手动点过「安装/更新服务」后，自动检测不再改写上游
static std::wstring g_autoFilledSocks = L"127.0.0.1:7890";   // 上游输入框里「自动填入」的当前值（默认值起步）
static ULONGLONG g_autoBackoffUntil = 0;
static ULONGLONG g_autoEnsureBackoffUntil = 0;   // 自动拉起/重启自由猫失败后的退避时间（避免每 4 秒重试一次）
static volatile LONG g_zymBusy = 0;              // 自由猫启动/重启操作的互斥标记
static volatile LONG g_netFixBusy = 0;           // 「修复网络」执行中的互斥标记
static HIMAGELIST g_statsIcons = NULL;           // 进程统计列表的小图标列表
static std::map<std::wstring, int> g_iconIndex;  // 小写 exe 名 -> 图标索引（缓存）

#include "Shell.h"

// ---------------- 本机加速器适配（自由猫 / Tyty / v2rayN / Clash 系等） ----------------
// 各加速器都会在本机开一个 SOCKS5（或混合）端口供其它程序使用。NetPen 需要两件事：
//   1) 知道它当前的本地端口：优先读它的配置，其次实时探测监听端口，最后回退到默认端口；
//   2) 需要时能拉起主程序（已在运行但端口没监听则重启一次）。
// 下面用一张目录表覆盖主流客户端，新增客户端只需补充条目和可选的配置读取分支。

struct AcceleratorSpec {
    std::wstring key;
    std::wstring name;
    int defaultPort;
    std::vector<std::wstring> procs;   // 小写进程名（主程序 + 内核）
    std::vector<std::wstring> exes;    // 主程序 exe 文件名（小写）
};

static const std::vector<AcceleratorSpec>& Accelerators()
{
    static const std::vector<AcceleratorSpec> list = {
        { L"ziyoumao",    L"自由猫",            7897,  { L"ziyoumao.exe", L"ziyoumaocore.exe", L"ziyoumaohelperservice.exe" }, { L"ziyoumao.exe" } },
        { L"tyty",        L"Tyty",              9674,  { L"tyty.exe", L"mihomo.exe", L"mihomo-alpha.exe", L"mihomo-party-run.exe" }, { L"tyty.exe" } },
        { L"v2rayn",      L"v2rayN",            10808, { L"v2rayn.exe", L"v2ray.exe", L"xray.exe" }, { L"v2rayn.exe" } },
        { L"clashverge",  L"Clash Verge",       7897,  { L"clash-verge.exe", L"verge-mihomo.exe", L"clash-verge-service.exe" }, { L"clash-verge.exe" } },
        { L"clashwin",    L"Clash for Windows", 7890,  { L"clash for windows.exe", L"clash-win64.exe" }, { L"clash for windows.exe" } },
        { L"mihomoparty", L"Mihomo Party",      7890,  { L"mihomo-party.exe", L"mihomo-party-run.exe" }, { L"mihomo-party.exe" } },
        { L"flclash",     L"FlClash",           7890,  { L"flclash.exe", L"flclashhelper.exe" }, { L"flclash.exe" } },
        { L"nekoray",     L"NekoRay",           2080,  { L"nekoray.exe", L"nekoray_core.exe", L"nekobox.exe", L"nekobox_core.exe" }, { L"nekoray.exe", L"nekobox.exe" } },
        { L"shadowsocks", L"Shadowsocks",       1080,  { L"shadowsocks.exe", L"sslocal.exe" }, { L"shadowsocks.exe" } },
    };
    return list;
}

static std::string WideToUtf8(const std::wstring& w);
static std::wstring Utf8ToWide(const std::string& s);
static std::string Trim(const std::string& s);
static std::string GetServiceState();
static std::string GetServiceSocksArg();
static bool ReadFileAll(const std::wstring& path, std::string* out);
static bool StartServiceByName(std::string* msg);
static bool StopServiceByName(std::string* msg);
static bool InstallService(const std::string& socks, const std::string& user, const std::string& pass, std::string* msg);
static void WriteExtensionProxyPolicy(const std::string& socks, bool force);
static std::wstring GetCtlText(HWND hwnd, int id);
static std::wstring LowerW(std::wstring s);

static bool IsElevated()
{
    HANDLE tok = NULL;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return false;
    TOKEN_ELEVATION te;
    DWORD sz = 0;
    BOOL ok = GetTokenInformation(tok, TokenElevation, &te, sizeof(te), &sz);
    CloseHandle(tok);
    return ok && te.TokenIsElevated;
}

static std::wstring GetEnvW(const wchar_t* name)
{
    wchar_t buf[MAX_PATH * 2] = L"";
    DWORD n = GetEnvironmentVariableW(name, buf, MAX_PATH * 2);
    return (n > 0 && n < MAX_PATH * 2) ? std::wstring(buf) : std::wstring();
}

static std::wstring DirName(const std::wstring& path)
{
    size_t s = path.find_last_of(L"\\/");
    return s == std::wstring::npos ? std::wstring() : path.substr(0, s);
}

static std::wstring BaseNameLower(const std::wstring& path)
{
    size_t s = path.find_last_of(L"\\/");
    return LowerW(s == std::wstring::npos ? path : path.substr(s + 1));
}

static bool FileExistsW(const std::wstring& p)
{
    return !p.empty() && GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES;
}

static bool IsDirW(const std::wstring& p)
{
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

struct ListenerInfo {
    int port;
    std::wstring exe;   // 小写 exe 名
    std::wstring path;  // 小写完整路径（拿得到时）
};

static std::map<DWORD, std::wstring> SnapshotProcessNames()
{
    std::map<DWORD, std::wstring> m;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return m;
    PROCESSENTRY32W pe;
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do { m[pe.th32ProcessID] = LowerW(pe.szExeFile); } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return m;
}

static std::vector<ListenerInfo> EnumLoopbackListeners()
{
    std::vector<ListenerInfo> out;
    DWORD size = 0;
    GetExtendedTcpTable(NULL, &size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_LISTENER, 0);
    if (size == 0) return out;
    std::vector<char> buf(size);
    if (GetExtendedTcpTable(buf.data(), &size, FALSE, AF_INET, TCP_TABLE_OWNER_PID_LISTENER, 0) != NO_ERROR) return out;
    MIB_TCPTABLE_OWNER_PID* t = (MIB_TCPTABLE_OWNER_PID*)buf.data();
    std::map<DWORD, std::wstring> procNames;
    bool haveNames = false;
    std::vector<int> seen;
    for (DWORD i = 0; i < t->dwNumEntries; ++i) {
        const MIB_TCPROW_OWNER_PID& e = t->table[i];
        // 只关心 127.0.0.1 或 0.0.0.0 监听的端口
        if (e.dwLocalAddr != 0 && e.dwLocalAddr != 0x0100007F) continue;
        int port = ntohs((u_short)e.dwLocalPort);
        if (port <= 0) continue;
        bool dup = false;
        for (int p : seen) if (p == port) { dup = true; break; }
        if (dup) continue;
        seen.push_back(port);
        ListenerInfo li;
        li.port = port;
        wchar_t path[MAX_PATH] = L"";
        DWORD plen = MAX_PATH;
        HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, e.dwOwningPid);
        if (hp) {
            if (QueryFullProcessImageNameW(hp, 0, path, &plen)) {
                li.path = LowerW(path);
                li.exe = BaseNameLower(li.path);
            }
            CloseHandle(hp);
        }
        // 高权限内核进程可能打不开，但进程名仍可从快照读到（避免丢失归属）
        if (li.exe.empty()) {
            if (!haveNames) { procNames = SnapshotProcessNames(); haveNames = true; }
            auto it = procNames.find(e.dwOwningPid);
            if (it != procNames.end()) li.exe = it->second;
        }
        out.push_back(li);
    }
    return out;
}

// 对 127.0.0.1:port 做 SOCKS5 握手探测：发送 [05 01 00]（只声明无认证），
// 回复 [05 00] 表示可直接用作上游；返回 true 且 methodOut=所选方法。
static bool ProbeSocks5(int port, unsigned char* methodOut)
{
    SOCKET s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == INVALID_SOCKET) return false;
    u_long nb = 1;
    ioctlsocket(s, FIONBIO, &nb);
    sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons((u_short)port);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    bool conn = false;
    if (connect(s, (sockaddr*)&a, sizeof(a)) == 0) conn = true;
    else if (WSAGetLastError() == WSAEWOULDBLOCK) {
        fd_set wf;
        FD_ZERO(&wf);
        FD_SET(s, &wf);
        timeval tv;
        tv.tv_sec = 0;
        tv.tv_usec = 250 * 1000;
        if (select(0, NULL, &wf, NULL, &tv) > 0) {
            int err = 0, len = sizeof(err);
            getsockopt(s, SOL_SOCKET, SO_ERROR, (char*)&err, &len);
            if (err == 0) conn = true;
        }
    }
    if (!conn) { closesocket(s); return false; }
    nb = 0;
    ioctlsocket(s, FIONBIO, &nb);
    DWORD rto = 400;
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (char*)&rto, sizeof(rto));
    unsigned char greet[3] = { 5, 1, 0 };
    if (send(s, (char*)greet, 3, 0) != 3) { closesocket(s); return false; }
    unsigned char r[2] = { 0, 0 };
    int n = recv(s, (char*)r, 2, 0);
    closesocket(s);
    if (n == 2 && r[0] == 5) {
        *methodOut = r[1];
        return true;
    }
    return false;
}

// 在文本中找 "key" 后面的整数（兼容 JSON 转义形式 \"key\":123 与普通 key: 123）
static int FindJsonIntAfter(const std::string& text, const char* key)
{
    size_t klen = strlen(key);
    size_t from = 0;
    while (true) {
        size_t p = text.find(key, from);
        if (p == std::string::npos) return 0;
        from = p + 1;
        size_t q = p + klen;
        // key 后面必须先跟（引号/反斜杠/空白）+ 冒号，避免命中别的前缀字段
        size_t colon = std::string::npos;
        for (size_t i = q; i < text.size() && i < q + 8; ++i) {
            if (text[i] == ':') { colon = i; break; }
            if (text[i] != '"' && text[i] != '\\' && text[i] != ' ' && text[i] != '\t') break;
        }
        if (colon == std::string::npos) continue;
        size_t i = colon + 1;
        while (i < text.size() && (text[i] == ' ' || text[i] == '\t' || text[i] == '"')) ++i;
        int v = 0; bool any = false;
        while (i < text.size() && text[i] >= '0' && text[i] <= '9') {
            v = v * 10 + (text[i] - '0'); ++i; any = true;
            if (v > 100000) break;
        }
        if (any && v >= 1 && v <= 65535) return v;
    }
}

// 找 "key": "字符串" 的字符串值（简单 JSON 扫描，够用于 v2rayN 的 Inbound 结构）
static std::string FindJsonStringAfter(const std::string& text, const char* key)
{
    size_t klen = strlen(key);
    size_t from = 0;
    while (true) {
        size_t p = text.find(key, from);
        if (p == std::string::npos) return "";
        from = p + 1;
        size_t i = p + klen;
        while (i < text.size() && (text[i] == '"' || text[i] == '\\' || text[i] == ' ' || text[i] == '\t')) ++i;
        if (i >= text.size() || text[i] != ':') continue;
        ++i;
        while (i < text.size() && (text[i] == ' ' || text[i] == '\t' || text[i] == '"')) ++i;
        size_t s = i;
        while (i < text.size() && text[i] != '"' && text[i] != ',' && text[i] != '}' && text[i] != ']' &&
               text[i] != '\r' && text[i] != '\n' && text[i] != ' ' && text[i] != '\t') ++i;
        return text.substr(s, i - s);
    }
}

// 在 YAML / 键值文本里找顶层端口字段（要求键位于行首，避免命中 proxies 列表里缩进的 port）
static int FindYamlPort(const std::string& text, const char* key)
{
    size_t klen = strlen(key);
    size_t pos = 0;
    while ((pos = text.find(key, pos)) != std::string::npos) {
        size_t before = pos;
        pos += klen;
        size_t ls = text.rfind('\n', before);
        ls = (ls == std::string::npos) ? 0 : ls + 1;
        // 允许文件开头的 UTF-8 BOM
        if (ls == 0 && text.size() >= 3 && (unsigned char)text[0] == 0xEF && (unsigned char)text[1] == 0xBB && (unsigned char)text[2] == 0xBF) ls = 3;
        // 允许行首带引号的键："mixed-port": 9674
        if (before != ls && !(before == ls + 1 && (text[ls] == '"' || text[ls] == '\''))) continue;
        if (pos < text.size() && (text[pos] == ':' || text[pos] == '"' || text[pos] == '\'' ||
                                  text[pos] == ' ' || text[pos] == '\t')) {
            // ok
        } else continue;
        size_t colon = text.find(':', pos);
        if (colon == std::string::npos) continue;
        bool onlyWs = true;
        for (size_t i = pos; i < colon; ++i)
            if (text[i] != ' ' && text[i] != '\t' && text[i] != '"' && text[i] != '\'') { onlyWs = false; break; }
        if (!onlyWs) continue;
        size_t i = colon + 1;
        while (i < text.size() && (text[i] == ' ' || text[i] == '\t' || text[i] == '"' || text[i] == '\'')) ++i;
        int v = 0; bool any = false;
        while (i < text.size() && text[i] >= '0' && text[i] <= '9') {
            v = v * 10 + (text[i] - '0'); ++i; any = true;
            if (v > 100000) break;
        }
        if (any && v >= 1 && v <= 65535) return v;
    }
    return 0;
}

static int DetectYamlMixedPort(const std::string& text, std::wstring* src, const std::wstring& label)
{
    if (text.empty()) return 0;
    // 加密/乱码文件直接放过：至少要求文本里有换行或冒号
    if (text.find(':') == std::string::npos) return 0;
    int port = FindYamlPort(text, "mixed-port");
    if (port > 0) { *src = label + L" mixed-port"; return port; }
    port = FindYamlPort(text, "mixedPort");
    if (port > 0) { *src = label + L" mixedPort"; return port; }
    port = FindYamlPort(text, "socks-port");
    if (port > 0) { *src = label + L" socks-port"; return port; }
    port = FindYamlPort(text, "socksPort");
    if (port > 0) { *src = label + L" socksPort"; return port; }
    port = FindYamlPort(text, "port");
    if (port > 0) { *src = label + L" port"; return port; }
    return 0;
}

// Tyty（Mihomo Party 分支）的配置落盘时做了简单的 Base64 + 固定密钥 XOR，这里只读不改。
static bool Base64Decode(const std::string& in, std::string* out)
{
    static signed char T[256];
    static bool init = false;
    if (!init) {
        for (int i = 0; i < 256; ++i) T[i] = -1;
        const char* a = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        for (int i = 0; i < 64; ++i) T[(unsigned char)a[i]] = (signed char)i;
        init = true;
    }
    std::string s;
    for (char c : in) if (c != ' ' && c != '\t' && c != '\r' && c != '\n') s += c;
    if (s.empty() || (s.size() % 4) != 0) return false;
    out->clear();
    for (size_t i = 0; i < s.size(); i += 4) {
        int v[4];
        for (int k = 0; k < 4; ++k) {
            char c = s[i + k];
            if (c == '=') v[k] = 0;
            else {
                v[k] = T[(unsigned char)c];
                if (v[k] < 0) return false;
            }
        }
        unsigned int n = ((unsigned)v[0] << 18) | ((unsigned)v[1] << 12) | ((unsigned)v[2] << 6) | (unsigned)v[3];
        out->push_back((char)((n >> 16) & 0xFF));
        if (s[i + 2] != '=') out->push_back((char)((n >> 8) & 0xFF));
        if (s[i + 3] != '=') out->push_back((char)(n & 0xFF));
    }
    return true;
}

static bool DecodeTytyConfig(const std::string& raw, std::string* out)
{
    // 明文 YAML（旧版或手动放置）直接使用
    if (raw.find("mixed-port") != std::string::npos || raw.find("socks-port") != std::string::npos)
        for (char c : raw) if (c == '\n' || c == ':') { *out = raw; return true; }
    static const char* kKey = "SIzLm51puIlCewdfDWCgWXQ_Kq-ST242UBEVBhKReO7guLPFH0=";
    std::string bin;
    if (!Base64Decode(raw, &bin) || bin.empty()) return false;
    size_t klen = strlen(kKey);
    out->resize(bin.size());
    for (size_t i = 0; i < bin.size(); ++i) (*out)[i] = (char)((unsigned char)bin[i] ^ (unsigned char)kKey[i % klen]);
    return out->find(':') != std::string::npos;
}

static int DetectV2rayNInboundPort(const std::string& text, std::wstring* src)
{
    // v2rayN 7.x: "Inbound" 可能是对象或数组；找到后逐个对象检查 Protocol / LocalPort
    size_t p = text.find("\"Inbound\"");
    if (p != std::string::npos) {
        size_t start = text.find_first_of("[{", p + 9);
        if (start != std::string::npos) {
            int objDepth = 0;
            size_t objStart = std::string::npos;
            int sockPort = 0, mixedPort = 0, anyPort = 0;
            for (size_t i = start; i < text.size(); ++i) {
                char c = text[i];
                if (c == '"') {
                    ++i;
                    while (i < text.size()) {
                        if (text[i] == '\\') { i += 2; continue; }
                        if (text[i] == '"') break;
                        ++i;
                    }
                    continue;
                }
                if (c == '{') {
                    if (objDepth == 0) objStart = i;
                    ++objDepth;
                } else if (c == '}') {
                    if (objDepth > 0) --objDepth;
                    if (objDepth == 0 && objStart != std::string::npos) {
                        std::string obj = text.substr(objStart, i - objStart + 1);
                        int port = FindJsonIntAfter(obj, "LocalPort");
                        std::string proto = FindJsonStringAfter(obj, "Protocol");
                        for (char& ch : proto) if (ch >= 'A' && ch <= 'Z') ch = (char)(ch - 'A' + 'a');
                        if (port > 0) {
                            if (proto == "mixed") mixedPort = port;
                            else if (proto == "socks") sockPort = port;
                            else if (proto.empty() && anyPort == 0) anyPort = port;
                        }
                        objStart = std::string::npos;
                    }
                } else if (c == ']' && objDepth == 0 && start != std::string::npos && text[start] == '[') {
                    break;
                }
            }
            if (mixedPort > 0) { *src = L"v2rayN 配置 Inbound mixed"; return mixedPort; }
            if (sockPort > 0) { *src = L"v2rayN 配置 Inbound socks"; return sockPort; }
            if (anyPort > 0) { *src = L"v2rayN 配置 Inbound"; return anyPort; }
        }
    }
    // 旧版/其它布局的兜底字段
    int v = FindJsonIntAfter(text, "\"SocksPort\"");
    if (v > 0) { *src = L"v2rayN 配置 SocksPort"; return v; }
    v = FindJsonIntAfter(text, "\"MixedPort\"");
    if (v > 0) { *src = L"v2rayN 配置 MixedPort"; return v; }
    return 0;
}

static std::mutex g_accExeMutex;
struct AccExeCache { std::wstring path; ULONGLONG tick; };
static std::map<std::wstring, AccExeCache> g_accExeCache;

static std::wstring CachedAcceleratorExe(const std::wstring& key)
{
    std::lock_guard<std::mutex> lk(g_accExeMutex);
    auto it = g_accExeCache.find(key);
    return it == g_accExeCache.end() ? std::wstring() : it->second.path;
}

// 读取各加速器配置里的本地混合 / SOCKS 端口；读不到返回 0
static int DetectAcceleratorPort(const AcceleratorSpec& a, std::wstring* src)
{
    const std::wstring& k = a.key;
    const std::wstring appdata = GetEnvW(L"APPDATA");
    const std::wstring local = GetEnvW(L"LOCALAPPDATA");
    const std::wstring userprofile = GetEnvW(L"USERPROFILE");
    std::string text;
    if (k == L"ziyoumao") {
        if (ReadFileAll(appdata + L"\\ziyoumao\\ziyoumao\\shared_preferences.json", &text)) {
            int port = FindJsonIntAfter(text, "mixed-port");
            if (port > 0) { *src = L"自由猫配置 mixed-port"; return port; }
            port = FindJsonIntAfter(text, "socks-port");
            if (port > 0) { *src = L"自由猫配置 socks-port"; return port; }
        }
        return 0;
    }
    if (k == L"tyty") {
        const std::wstring files[] = { appdata + L"\\tyty\\mihomo.yaml", appdata + L"\\tyty\\work\\config.yaml" };
        for (const auto& f : files) {
            if (!ReadFileAll(f, &text)) continue;
            std::string plain;
            if (!DecodeTytyConfig(text, &plain)) continue;
            int port = DetectYamlMixedPort(plain, src, L"Tyty 配置");
            if (port > 0) return port;
        }
        return 0;
    }
    if (k == L"v2rayn") {
        std::vector<std::wstring> files;
        std::wstring exe = CachedAcceleratorExe(k);
        if (!exe.empty()) files.push_back(DirName(exe) + L"\\guiConfigs\\guiNConfig.json");
        files.push_back(appdata + L"\\v2rayN\\guiConfigs\\guiNConfig.json");
        files.push_back(local + L"\\v2rayN\\guiConfigs\\guiNConfig.json");
        files.push_back(appdata + L"\\v2rayN\\guiNConfig.json");
        for (const auto& f : files) {
            if (!ReadFileAll(f, &text)) continue;
            int port = DetectV2rayNInboundPort(text, src);
            if (port > 0) return port;
        }
        return 0;
    }
    if (k == L"clashverge") {
        const std::wstring files[] = {
            appdata + L"\\io.github.clash-verge-rev.clash-verge-rev\\clash-verge.yaml",
            appdata + L"\\io.github.clash-verge-rev.clash-verge-rev\\config.yaml",
            appdata + L"\\clash-verge\\clash-verge.yaml",
        };
        for (const auto& f : files) {
            if (!ReadFileAll(f, &text)) continue;
            int port = DetectYamlMixedPort(text, src, L"Clash Verge 配置");
            if (port > 0) return port;
        }
        return 0;
    }
    if (k == L"clashwin") {
        const std::wstring files[] = { userprofile + L"\\.config\\clash\\config.yaml", appdata + L"\\Clash for Windows\\config.yaml" };
        for (const auto& f : files) {
            if (!ReadFileAll(f, &text)) continue;
            int port = DetectYamlMixedPort(text, src, L"Clash for Windows 配置");
            if (port > 0) return port;
        }
        return 0;
    }
    if (k == L"mihomoparty") {
        const std::wstring files[] = { appdata + L"\\mihomo-party\\work\\config.yaml", appdata + L"\\mihomo-party\\config.yaml", appdata + L"\\mihomo-party\\mihomo.yaml" };
        for (const auto& f : files) {
            if (!ReadFileAll(f, &text)) continue;
            int port = DetectYamlMixedPort(text, src, L"Mihomo Party 配置");
            if (port > 0) return port;
        }
        return 0;
    }
    if (k == L"flclash") {
        const std::wstring files[] = { appdata + L"\\com.follow.clash\\work\\config.yaml", appdata + L"\\com.follow.clash\\config.yaml" };
        for (const auto& f : files) {
            if (!ReadFileAll(f, &text)) continue;
            int port = DetectYamlMixedPort(text, src, L"FlClash 配置");
            if (port > 0) return port;
        }
        return 0;
    }
    if (k == L"shadowsocks") {
        const std::wstring files[] = { appdata + L"\\shadowsocks\\gui-config.json", appdata + L"\\Shadowsocks\\gui-config.json" };
        for (const auto& f : files) {
            if (!ReadFileAll(f, &text)) continue;
            int port = FindJsonIntAfter(text, "localPort");
            if (port <= 0) port = FindJsonIntAfter(text, "local_port");
            if (port > 0) { *src = L"Shadowsocks 配置 localPort"; return port; }
        }
        return 0;
    }
    (void)userprofile;
    (void)local;
    // NekoRay / NekoBox 等配置结构复杂，交给实时端口探测与默认端口
    return 0;
}

// 读取 Windows 系统代理设置里指向本机的端口（例如 127.0.0.1:7897 或 http=...;socks=127.0.0.1:7897）
static int DetectSystemProxyPort(std::wstring* src)
{
    wchar_t buf[512] = L"";
    DWORD sz = sizeof(buf), type = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Internet Settings", L"ProxyServer",
                     RRF_RT_REG_SZ, &type, buf, &sz) != ERROR_SUCCESS)
        return 0;
    std::wstring s = buf;
    size_t pos = 0;
    while ((pos = s.find(L':', pos)) != std::wstring::npos) {
        int v = 0, n = 0;
        size_t i = pos + 1;
        while (i < s.size() && s[i] >= L'0' && s[i] <= L'9' && n < 6) { v = v * 10 + (s[i] - L'0'); ++i; ++n; }
        if (n >= 2 && v >= 1 && v <= 65535) {
            std::wstring host = s.substr(0, pos);
            size_t eq = host.find_last_of(L'=');
            if (eq != std::wstring::npos) host = host.substr(eq + 1);
            if (host == L"127.0.0.1" || host == L"localhost" || host == L"[::1]") { *src = L"系统代理设置"; return v; }
        }
        pos += 1;
    }
    return 0;
}

// ---------------- 进程级控制（查找主程序 / 启动 / 必要时重启） ----------------

struct ZymBusyGuard {
    ~ZymBusyGuard() { InterlockedExchange(&g_zymBusy, 0); }
};

static bool IsProcessRunningExe(const wchar_t* exeName)
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe;
    pe.dwSize = sizeof(pe);
    bool found = false;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, exeName) == 0) { found = true; break; }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return found;
}

static bool IsAcceleratorRunning(const AcceleratorSpec& a)
{
    for (const auto& p : a.procs) if (IsProcessRunningExe(p.c_str())) return true;
    return false;
}

static bool KillProcessesByName(const wchar_t* exeName)
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe;
    pe.dwSize = sizeof(pe);
    bool any = false;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (_wcsicmp(pe.szExeFile, exeName) == 0) {
                HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, pe.th32ProcessID);
                if (h) {
                    if (TerminateProcess(h, 1)) any = true;
                    CloseHandle(h);
                }
            }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return any;
}

static bool IsSameOrUnderDir(const std::wstring& pathLower, const std::wstring& dirLower)
{
    if (dirLower.empty() || pathLower.size() <= dirLower.size()) return false;
    if (pathLower.compare(0, dirLower.size(), dirLower) != 0) return false;
    return pathLower[dirLower.size()] == L'\\';
}

// 结束加速器主程序与同一安装目录下的内核进程（v2rayN 的 xray/sing-box、mihomo 内核等）
static void KillAcceleratorProcesses(const AcceleratorSpec& a, const std::wstring& exePath)
{
    for (const auto& e : a.exes) KillProcessesByName(e.c_str());
    std::wstring dir = LowerW(DirName(exePath));
    if (dir.empty()) return;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    PROCESSENTRY32W pe;
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            std::wstring nm = LowerW(pe.szExeFile);
            bool inProcs = false;
            for (const auto& p : a.procs) if (nm == p) { inProcs = true; break; }
            if (!inProcs) continue;
            HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
            if (!hp) continue;
            wchar_t path[MAX_PATH] = L"";
            DWORD plen = MAX_PATH;
            bool same = QueryFullProcessImageNameW(hp, 0, path, &plen) && IsSameOrUnderDir(LowerW(path), dir);
            CloseHandle(hp);
            if (!same) continue;
            HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, pe.th32ProcessID);
            if (h) { TerminateProcess(h, 1); CloseHandle(h); }
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
}

static bool IsPortListeningLocal(int port)
{
    std::vector<ListenerInfo> ls = EnumLoopbackListeners();
    for (const auto& li : ls) if (li.port == port) return true;
    return false;
}

static bool StartAcceleratorExe(const std::wstring& exe)
{
    std::wstring dir = DirName(exe);
    std::wstring cmd = L"\"" + exe + L"\"";
    std::vector<wchar_t> cmdbuf(cmd.begin(), cmd.end());
    cmdbuf.push_back(0);
    STARTUPINFOW si;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof(pi));
    BOOL ok = CreateProcessW(exe.c_str(), cmdbuf.data(), NULL, NULL, FALSE, 0, NULL, dir.empty() ? NULL : dir.c_str(), &si, &pi);
    if (ok) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    return ok != FALSE;
}

static bool WaitPortListening(int port, int timeoutMs)
{
    ULONGLONG t0 = GetTickCount64();
    while (GetTickCount64() - t0 < (ULONGLONG)timeoutMs) {
        if (IsPortListeningLocal(port)) return true;
        Sleep(400);
    }
    return IsPortListeningLocal(port);
}

// 从运行中的进程取主程序完整路径（便携版加速器没有注册表项时最可靠）
static std::wstring RunningExePath(const AcceleratorSpec& a)
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return L"";
    std::wstring found;
    PROCESSENTRY32W pe;
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            std::wstring nm = LowerW(pe.szExeFile);
            bool hit = false;
            for (const auto& e : a.exes) if (nm == e) { hit = true; break; }
            if (!hit) continue;
            HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
            if (!hp) continue;
            wchar_t path[MAX_PATH] = L"";
            DWORD plen = MAX_PATH;
            if (QueryFullProcessImageNameW(hp, 0, path, &plen) && FileExistsW(path)) {
                found = path;
                CloseHandle(hp);
                break;
            }
            CloseHandle(hp);
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return found;
}

static std::wstring StripIconIndex(std::wstring s)
{
    while (!s.empty() && (s.front() == L'"' || s.front() == L' ')) s.erase(s.begin());
    while (!s.empty() && (s.back() == L'"' || s.back() == L' ')) s.pop_back();
    size_t comma = s.find_last_of(L',');
    if (comma != std::wstring::npos) {
        bool digits = comma + 1 < s.size();
        for (size_t i = comma + 1; i < s.size(); ++i) if (s[i] < L'0' || s[i] > L'9') { digits = false; break; }
        if (digits) s = s.substr(0, comma);
    }
    wchar_t exp[MAX_PATH * 2] = L"";
    if (s.find(L'%') != std::wstring::npos && ExpandEnvironmentStringsW(s.c_str(), exp, MAX_PATH * 2) > 0) s = exp;
    return s;
}

static bool ExeNameOfPathMatches(const std::wstring& path, const AcceleratorSpec& a)
{
    std::wstring base = BaseNameLower(path);
    for (const auto& e : a.exes) if (base == e) return true;
    return false;
}

// 已安装程序：注册表卸载项（DisplayIcon / InstallLocation）
static std::wstring FindExeInRegistry(const AcceleratorSpec& a)
{
    struct Root { HKEY hive; const wchar_t* sub; };
    const Root roots[] = {
        { HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall" },
        { HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Uninstall" },
        { HKEY_CURRENT_USER,  L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall" },
    };
    std::wstring nameLower = LowerW(a.name);
    for (const auto& r : roots) {
        HKEY k = NULL;
        if (RegOpenKeyExW(r.hive, r.sub, 0, KEY_READ, &k) != ERROR_SUCCESS) continue;
        for (DWORD idx = 0;; ++idx) {
            wchar_t subName[256] = L"";
            DWORD n = 256;
            if (RegEnumKeyExW(k, idx, subName, &n, NULL, NULL, NULL, NULL) != ERROR_SUCCESS) break;
            HKEY sk = NULL;
            if (RegOpenKeyExW(k, subName, 0, KEY_READ, &sk) != ERROR_SUCCESS) continue;
            auto readStr = [&](const wchar_t* v, std::wstring* out) -> bool {
                wchar_t buf[1024] = L"";
                DWORD sz = sizeof(buf), type = 0;
                if (RegQueryValueExW(sk, v, NULL, &type, (BYTE*)buf, &sz) != ERROR_SUCCESS || (type != REG_SZ && type != REG_EXPAND_SZ)) return false;
                buf[1023] = 0;
                *out = buf;
                return true;
            };
            std::wstring disp, icon, loc, uninst;
            bool hd = readStr(L"DisplayName", &disp), hi = readStr(L"DisplayIcon", &icon), hl = readStr(L"InstallLocation", &loc), hu = readStr(L"UninstallString", &uninst);
            std::wstring dl = LowerW(disp);
            bool nameHit = hd && (dl.find(nameLower) != std::wstring::npos || (LowerW(a.key) == L"ziyoumao" && dl.find(L"自由猫") != std::wstring::npos));
            if (!nameHit && hd) {
                for (const auto& e : a.exes) {
                    std::wstring stem = e.substr(0, e.size() > 4 ? e.size() - 4 : 0);
                    if (dl.find(stem) != std::wstring::npos) { nameHit = true; break; }
                }
            }
            if (hi) {
                std::wstring p = StripIconIndex(icon);
                if (ExeNameOfPathMatches(p, a) && FileExistsW(p)) { RegCloseKey(sk); RegCloseKey(k); return p; }
                std::wstring pb = DirName(p);
                if (!pb.empty()) {
                    for (const auto& e : a.exes) {
                        std::wstring c = pb + L"\\" + e;
                        if (FileExistsW(c)) { RegCloseKey(sk); RegCloseKey(k); return c; }
                    }
                }
            }
            if (hl && nameHit) {
                std::wstring p = StripIconIndex(loc);
                for (const auto& e : a.exes) {
                    std::wstring c = p + (p.empty() || p.back() == L'\\' ? L"" : L"\\") + e;
                    if (FileExistsW(c)) { RegCloseKey(sk); RegCloseKey(k); return c; }
                }
            }
            if (hu) {
                size_t q1 = uninst.find(L'"'), q2 = (q1 == std::wstring::npos) ? std::string::npos : uninst.find(L'"', q1 + 1);
                if (q1 != std::wstring::npos && q2 != std::wstring::npos) {
                    std::wstring udir = DirName(uninst.substr(q1 + 1, q2 - q1 - 1));
                    for (const auto& e : a.exes) {
                        std::wstring c = udir + L"\\" + e;
                        if (FileExistsW(c)) { RegCloseKey(sk); RegCloseKey(k); return c; }
                    }
                }
            }
            RegCloseKey(sk);
        }
        RegCloseKey(k);
    }
    return L"";
}

// App Paths 注册项（安装型程序常用）
static std::wstring FindExeInAppPaths(const AcceleratorSpec& a)
{
    for (const auto& e : a.exes) {
        const wchar_t* prefixes[] = { L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\App Paths\\", L"SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\App Paths\\" };
        for (const wchar_t* pfx : prefixes) {
            std::wstring key = std::wstring(pfx) + e;
            for (HKEY hive : { HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER }) {
                wchar_t buf[MAX_PATH * 2] = L"";
                DWORD sz = sizeof(buf), type = 0;
                if (RegGetValueW(hive, key.c_str(), NULL, RRF_RT_REG_SZ, &type, buf, &sz) == ERROR_SUCCESS) {
                    std::wstring p = StripIconIndex(buf);
                    if (FileExistsW(p)) return p;
                }
            }
        }
    }
    return L"";
}

// 有界目录搜索：覆盖便携版（桌面 / 下载 / 各盘常见目录）与安装目录
static bool SearchDirForExes(const std::wstring& root, const AcceleratorSpec& a, int maxDepth, int maxDirs, std::wstring* found)
{
    if (root.empty() || !IsDirW(root)) return false;
    struct Item { std::wstring dir; int depth; };
    std::vector<Item> queue;
    queue.push_back({ root, 0 });
    int visited = 0;
    size_t head = 0;
    while (head < queue.size() && visited < maxDirs) {
        Item it = queue[head++];
        ++visited;
        std::wstring pattern = it.dir;
        if (!pattern.empty() && pattern.back() != L'\\') pattern += L'\\';
        pattern += L"*";
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW(pattern.c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) continue;
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                if (it.depth >= maxDepth) continue;
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue;
                if (fd.cFileName[0] == L'.') continue;
                std::wstring nl = LowerW(fd.cFileName);
                if (nl == L"node_modules" || nl == L"$recycle.bin" || nl == L"system volume information" ||
                    nl == L"windows" || nl == L"winsxs" || nl == L".git" || nl == L"cache" || nl == L"code cache") continue;
                std::wstring child = it.dir;
                if (!child.empty() && child.back() != L'\\') child += L'\\';
                child += fd.cFileName;
                queue.push_back({ child, it.depth + 1 });
            } else {
                std::wstring bl = LowerW(fd.cFileName);
                for (const auto& e : a.exes) {
                    if (bl == e) {
                        std::wstring full = it.dir;
                        if (!full.empty() && full.back() != L'\\') full += L'\\';
                        full += fd.cFileName;
                        *found = full;
                        FindClose(h);
                        return true;
                    }
                }
            }
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    return false;
}

static std::wstring FindAcceleratorExe(const AcceleratorSpec& a)
{
    std::lock_guard<std::mutex> lk(g_accExeMutex);
    ULONGLONG now = GetTickCount64();
    auto it = g_accExeCache.find(a.key);
    if (it != g_accExeCache.end()) {
        if (!it->second.path.empty() && FileExistsW(it->second.path)) return it->second.path;
        if (it->second.path.empty() && now - it->second.tick < 15000) return L"";   // 空结果短暂缓存，避免每轮都全盘找
    }
    std::wstring found;
    // 0) 已经启动：直接从进程取路径（便携版也适用）
    found = RunningExePath(a);
    if (found.empty() && a.key == L"ziyoumao") {
        const std::wstring tries[] = { GetEnvW(L"LOCALAPPDATA") + L"\\Programs\\ziyoumao\\ziyoumao.exe",
                                       GetEnvW(L"ProgramFiles") + L"\\ziyoumao\\ziyoumao.exe" };
        for (const auto& p : tries) if (FileExistsW(p)) { found = p; break; }
    }
    if (found.empty()) found = FindExeInAppPaths(a);
    if (found.empty()) found = FindExeInRegistry(a);
    if (found.empty()) {
        std::vector<std::wstring> roots = {
            GetEnvW(L"USERPROFILE") + L"\\Desktop",
            GetEnvW(L"USERPROFILE") + L"\\Downloads",
            GetEnvW(L"LOCALAPPDATA") + L"\\Programs",
            GetEnvW(L"LOCALAPPDATA"),
            GetEnvW(L"APPDATA"),
            GetEnvW(L"ProgramFiles"),
            GetEnvW(L"ProgramFiles(x86)"),
        };
        for (const auto& r : roots) if (SearchDirForExes(r, a, 4, 2500, &found)) break;
    }
    g_accExeCache[a.key] = { found, now };
    return found;
}

// 根据监听端口的进程名 / 路径 / 端口判断它属于哪个加速器
static int AcceleratorIndexForListener(const ListenerInfo& li, int port = 0)
{
    const auto& list = Accelerators();
    struct Hint { const wchar_t* key; const wchar_t* needle; };
    if (!li.path.empty()) {
        static const Hint hints[] = {
            { L"ziyoumao", L"\\ziyoumao\\" }, { L"ziyoumao", L"ziyoumao" },
            { L"tyty", L"\\tyty\\" },
            { L"v2rayn", L"\\v2rayn" },
            { L"clashverge", L"clash-verge" }, { L"clashverge", L"verge-mihomo" },
            { L"clashwin", L"\\clash for windows\\" }, { L"clashwin", L"clash-win64" },
            { L"mihomoparty", L"mihomo-party" },
            { L"flclash", L"flclash" },
            { L"nekoray", L"nekoray" }, { L"nekoray", L"nekobox" },
            { L"shadowsocks", L"shadowsocks" },
        };
        for (const auto& h : hints) {
            if (li.path.find(h.needle) != std::wstring::npos) {
                for (size_t i = 0; i < list.size(); ++i) if (list[i].key == h.key) return (int)i;
            }
        }
    }
    // 再按主程序名归属
    for (size_t i = 0; i < list.size(); ++i)
        for (const auto& e : list[i].exes) if (li.exe == e) return (int)i;
    // 名称带有明确品牌词的内核 / 服务进程
    static const Hint procHints[] = {
        { L"ziyoumao", L"ziyoumao" }, { L"tyty", L"tyty" }, { L"v2rayn", L"v2ray" }, { L"v2rayn", L"xray" },
        { L"flclash", L"flclash" }, { L"nekoray", L"neko" }, { L"shadowsocks", L"shadowsocks" },
    };
    for (const auto& h : procHints) {
        if (li.exe.find(h.needle) != std::wstring::npos) {
            for (size_t i = 0; i < list.size(); ++i) if (list[i].key == h.key) return (int)i;
        }
    }
    // 内核进程名通用（mihomo.exe / sing-box.exe 等）时，用各加速器配置里的端口做最后归属
    if (port > 0) {
        for (size_t i = 0; i < list.size(); ++i) {
            std::wstring src;
            if (DetectAcceleratorPort(list[i], &src) == port) return (int)i;
        }
    }
    return -1;
}

// 扫描本机回环监听端口，找出可作为上游的 SOCKS5 代理（无认证优先；优先加速器配置端口与已知进程名）
static bool DetectSocks5(std::string* endpoint, std::wstring* ownerLabel)
{
    std::vector<ListenerInfo> ls = EnumLoopbackListeners();
    const auto& accs = Accelerators();
    std::vector<int> accPorts;
    accPorts.reserve(accs.size());
    for (const auto& a : accs) {
        std::wstring src;
        accPorts.push_back(DetectAcceleratorPort(a, &src));
    }
    // 系统进程/自身/已知非代理进程的端口先排除
    static const wchar_t* kSkip[] = { L"svchost.exe", L"lsass.exe", L"services.exe", L"spoolsv.exe", L"wininit.exe", L"system",
                                      L"mqsvc.exe", L"netpentray.exe", L"netpenapp.exe", L"netpenui.exe", L"netpenrelay.exe",
                                      L"msedge.exe", L"doubao.exe", L"weixin.exe", L"workbuddy-app.exe", L"steam.exe" };
    static const wchar_t* kPrefer[] = { L"ziyoumao", L"tyty", L"clash", L"mihomo", L"verge", L"v2ray", L"xray", L"sing-box", L"singbox",
                                        L"nekoray", L"nekobox", L"flclash", L"shadowsocks", L"sslocal", L"trojan", L"hysteria", L"proxy", L"core" };
    auto isSkipped = [&](const std::wstring& exe) {
        for (auto* k : kSkip) if (exe == k) return true;
        return false;
    };
    auto score = [&](const ListenerInfo& li) {
        // 优先「加速器配置里写的端口」：高权限内核拿不到进程名时也能识别
        for (size_t i = 0; i < accs.size(); ++i)
            if (accPorts[i] > 0 && li.port == accPorts[i]) return 200 - (int)i;
        // 其次按安装路径归属
        if (AcceleratorIndexForListener(li) >= 0) return 150;
        const std::wstring& exe = li.exe;
        for (size_t i = 0; i < sizeof(kPrefer) / sizeof(kPrefer[0]); ++i)
            if (exe.find(kPrefer[i]) != std::wstring::npos) return 100 - (int)i;
        return 0;
    };
    std::vector<ListenerInfo> cands;
    for (const auto& li : ls) if (!isSkipped(li.exe)) cands.push_back(li);
    std::stable_sort(cands.begin(), cands.end(), [&](const ListenerInfo& a, const ListenerInfo& b) {
        return score(a) > score(b);
    });
    int tried = 0;
    ULONGLONG t0 = GetTickCount64();
    for (const auto& c : cands) {
        if (++tried > 80) break;
        // 优先探测代理类进程（排在最前）；其余未命中关键词的监听端口只给 2.5 秒总预算，避免扫描拖太久
        if (score(c) == 0 && GetTickCount64() - t0 > 2500) break;
        unsigned char m = 0xFF;
        if (!ProbeSocks5(c.port, &m)) continue;
        if (m == 0x00) {
            char b[64];
            sprintf_s(b, "127.0.0.1:%d", c.port);
            *endpoint = b;
            int idx = AcceleratorIndexForListener(c, c.port);
            if (idx >= 0) *ownerLabel = accs[idx].name;
            else *ownerLabel = c.exe.empty() ? L"本地 SOCKS5" : c.exe;
            return true;
        }
        // 需要认证（0x02）或其他方法：跳过
    }
    return false;
}

struct UpstreamInfo {
    bool found = false;
    bool listening = false;
    std::string endpoint;
    std::wstring label;
    int accIndex = -1;   // 来自哪个加速器的配置/进程（-1 表示未知）
};

// 确定上游：优先实时探测到的可用 SOCKS5；没有则回退到「各加速器配置端口 / 系统代理端口」作为预期上游
static UpstreamInfo DetectUpstream()
{
    UpstreamInfo u;
    std::string det;
    std::wstring owner;
    if (DetectSocks5(&det, &owner)) {
        u.found = true;
        u.listening = true;
        u.endpoint = det;
        u.label = owner.empty() ? L"自动识别（本地 SOCKS5）" : (L"自动识别，来自 " + owner);
        const auto& accs = Accelerators();
        for (size_t i = 0; i < accs.size(); ++i) if (owner == accs[i].name) { u.accIndex = (int)i; break; }
        return u;
    }
    const auto& accs = Accelerators();
    for (size_t i = 0; i < accs.size(); ++i) {
        std::wstring src;
        int port = DetectAcceleratorPort(accs[i], &src);
        if (port > 0) {
            char b[64];
            sprintf_s(b, "127.0.0.1:%d", port);
            u.found = true;
            u.listening = false;
            u.endpoint = b;
            u.label = accs[i].name + L"配置端口 " + std::to_wstring(port) + L" 未监听（" + src + L"）";
            u.accIndex = (int)i;
            return u;
        }
    }
    std::wstring src;
    int port = DetectSystemProxyPort(&src);
    if (port > 0) {
        char b[64];
        sprintf_s(b, "127.0.0.1:%d", port);
        u.found = true;
        u.listening = false;
        u.endpoint = b;
        u.label = src + L"，端口当前未监听";
        return u;
    }
    return u;
}

// 确保某个加速器在运行且本地端口在监听：没跑→启动；在跑但端口不监听（未连接）→结束相关进程后重启一次
static bool EnsureAccelerator(const AcceleratorSpec& a, int portHint, std::wstring* note)
{
    if (InterlockedCompareExchange(&g_zymBusy, 1, 0) != 0) {
        if (note) *note = a.name + L"：正在处理中…";
        return false;
    }
    ZymBusyGuard guard;
    int port = portHint;
    std::wstring src;
    if (port <= 0) port = DetectAcceleratorPort(a, &src);
    if (port <= 0) port = a.defaultPort;
    std::wstring portW = std::to_wstring(port);
    bool running = IsAcceleratorRunning(a);
    if (port > 0 && IsPortListeningLocal(port)) {
        if (note) *note = a.name + L"：" + (running ? L"在运行，端口 " : L"端口 ") + portW + L" 已在监听";
        return true;
    }
    std::wstring exe = FindAcceleratorExe(a);
    if (exe.empty()) {
        if (note) *note = L"未找到 " + a.name + L" 主程序，无法自动启动";
        return false;
    }
    if (running) {
        // 主程序在跑但端口没监听：多半是没连接/内核没起来。结束主程序和同目录内核后重新启动
        KillAcceleratorProcesses(a, exe);
        for (int i = 0; i < 16; ++i) {
            if (!IsAcceleratorRunning(a)) break;
            Sleep(250);
        }
        // 等旧内核把端口放掉，避免新内核起来前误判成「已监听」
        for (int i = 0; i < 15 && IsPortListeningLocal(port); ++i) Sleep(200);
        if (!StartAcceleratorExe(exe)) {
            if (note) *note = a.name + L"：重启失败，无法创建进程";
            return false;
        }
        if (WaitPortListening(port, 20000)) {
            if (note) *note = a.name + L"：未连接，已自动重启，端口 " + portW + L" 已监听";
            return true;
        }
        if (note) *note = a.name + L"：已重启，但端口 " + portW + L" 仍未监听";
        return false;
    }
    if (!StartAcceleratorExe(exe)) {
        if (note) *note = a.name + L"：启动失败，无法创建进程";
        return false;
    }
    if (WaitPortListening(port, 20000)) {
        if (note) *note = a.name + L"：已自动启动，端口 " + portW + L" 已监听";
        return true;
    }
    if (note) *note = a.name + L"：已启动，但 20 秒内端口 " + portW + L" 未监听";
    return false;
}

// 自动挑选要拉起的加速器：优先 label 指向的那个；否则按「已运行 → 有配置端口 → 已安装」顺序尝试
static bool EnsureAnyAccelerator(const std::wstring& preferKey, int preferAccIndex, std::wstring* note)
{
    const auto& accs = Accelerators();
    std::vector<int> order;
    auto add = [&](int idx) {
        if (idx < 0 || idx >= (int)accs.size()) return;
        for (int x : order) if (x == idx) return;
        order.push_back(idx);
    };
    if (preferAccIndex >= 0) add(preferAccIndex);
    if (!preferKey.empty()) {
        for (size_t i = 0; i < accs.size(); ++i) if (accs[i].key == preferKey) add((int)i);
    }
    // 已运行且已安装主程序的
    for (size_t i = 0; i < accs.size(); ++i) {
        if (!IsAcceleratorRunning(accs[i])) continue;
        if (!FindAcceleratorExe(accs[i]).empty()) add((int)i);
    }
    // 有配置端口的
    for (size_t i = 0; i < accs.size(); ++i) {
        std::wstring src;
        if (DetectAcceleratorPort(accs[i], &src) > 0 && !FindAcceleratorExe(accs[i]).empty()) add((int)i);
    }
    // 其余已安装的
    for (size_t i = 0; i < accs.size(); ++i) {
        if (!FindAcceleratorExe(accs[i]).empty()) add((int)i);
    }
    for (int idx : order) {
        if (EnsureAccelerator(accs[idx], idx == preferAccIndex ? 0 : 0, note)) return true;
    }
    if (order.empty()) {
        if (note) *note = L"未检测到已安装的加速器（支持自由猫、Tyty、v2rayN、Clash Verge 等）";
    }
    return false;
}

// ---------------- 全局代理接管检测（系统代理 / TUN 虚拟网卡） ----------------

struct TakeoverInfo {
    bool sysProxy = false;       // HKCU ProxyEnable=1 且指向本机
    bool tunUp = false;          // Wintun/TAP 类虚拟网卡处于 Up（加速器 TUN 模式）
    std::wstring proxyServer;
};

static bool DetectTakeover(TakeoverInfo* ti)
{
    ti->sysProxy = false;
    ti->tunUp = false;
    ti->proxyServer.clear();
    DWORD pe = 0, psz = sizeof(pe), ptype = 0;
    wchar_t buf[512] = L"";
    DWORD sz = sizeof(buf), type = 0;
    const wchar_t* kInet = L"Software\\Microsoft\\Windows\\CurrentVersion\\Internet Settings";
    if (RegGetValueW(HKEY_CURRENT_USER, kInet, L"ProxyEnable", RRF_RT_REG_DWORD, &ptype, &pe, &psz) == ERROR_SUCCESS && pe != 0 &&
        RegGetValueW(HKEY_CURRENT_USER, kInet, L"ProxyServer", RRF_RT_REG_SZ, &type, buf, &sz) == ERROR_SUCCESS) {
        std::wstring s = buf, low;
        for (wchar_t c : s) low += (c >= L'A' && c <= L'Z') ? (wchar_t)(c - L'A' + L'a') : c;
        if (low.find(L"127.0.0.1") != std::wstring::npos || low.find(L"localhost") != std::wstring::npos) {
            ti->sysProxy = true;
            ti->proxyServer = s;
        }
    }
    ULONG asz = 0;
    const ULONG kFlags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST | GAA_FLAG_SKIP_DNS_SERVER;
    if (GetAdaptersAddresses(AF_INET, kFlags, NULL, NULL, &asz) == ERROR_BUFFER_OVERFLOW && asz > 0) {
        std::vector<char> ab(asz);
        PIP_ADAPTER_ADDRESSES aa = (PIP_ADAPTER_ADDRESSES)ab.data();
        if (GetAdaptersAddresses(AF_INET, kFlags, NULL, aa, &asz) == NO_ERROR) {
            for (; aa; aa = aa->Next) {
                if (aa->OperStatus != IfOperStatusUp) continue;
                std::wstring desc = aa->Description ? aa->Description : L"", low;
                for (wchar_t c : desc) low += (c >= L'A' && c <= L'Z') ? (wchar_t)(c - L'A' + L'a') : c;
                if (low.find(L"wintun") != std::wstring::npos || low.find(L"tap-windows") != std::wstring::npos ||
                    low.find(L"ziyoumao") != std::wstring::npos || low.find(L"tyty") != std::wstring::npos ||
                    low.find(L"clash") != std::wstring::npos || low.find(L"mihomo") != std::wstring::npos ||
                    low.find(L"sing-box") != std::wstring::npos || low.find(L"meta") != std::wstring::npos) {
                    ti->tunUp = true;
                    break;
                }
            }
        }
    }
    return ti->sysProxy || ti->tunUp;
}

// 关闭当前用户的系统代理（HKCU ProxyEnable=0），并通知 WinINet 设置已变更
static bool DisableSystemProxy()
{
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Internet Settings", 0, KEY_SET_VALUE, &k) != ERROR_SUCCESS)
        return false;
    DWORD zero = 0;
    LONG rc = RegSetValueExW(k, L"ProxyEnable", 0, REG_DWORD, (const BYTE*)&zero, sizeof(zero));
    RegCloseKey(k);
    if (rc != ERROR_SUCCESS) return false;
    HMODULE w = LoadLibraryW(L"wininet.dll");
    if (w) {
        typedef BOOL (WINAPI *FnISO)(void*, DWORD, LPVOID, DWORD);
        auto f = (FnISO)GetProcAddress(w, "InternetSetOptionW");
        if (f) { f(NULL, 39 /*INTERNET_OPTION_SETTINGS_CHANGED*/, NULL, 0); f(NULL, 37 /*INTERNET_OPTION_REFRESH*/, NULL, 0); }
    }
    return true;
}

#include "../shared/NetFix.h"

struct AutoResult {
    std::wstring note;
    std::string socksDetected;   // 非空则回填到输入框
    bool ok;
};

static void AutoWorker(HWND hwnd, std::string socksEdit, std::string user, std::string pass)
{
    AutoResult* r = new AutoResult();
    r->ok = true;
    UpstreamInfo u = DetectUpstream();
    std::string detected = u.endpoint;
    std::wstring label = u.label;
    bool found = u.found;
    if (found) r->socksDetected = detected;

    // 加速器没连上（配置端口没监听）或完全没发现上游时：自动拉起 / 必要时重启，再重新探测
    std::wstring accNote;
    bool candidate = !found || (!u.listening && u.accIndex >= 0);
    if (g_automatic && candidate && g_manualSocks == 0 && GetTickCount64() >= g_autoEnsureBackoffUntil) {
        std::wstring preferKey;
        if (u.accIndex >= 0) preferKey = Accelerators()[u.accIndex].key;
        bool ok = EnsureAnyAccelerator(preferKey, u.accIndex, &accNote);
        if (ok) {
            UpstreamInfo u2 = DetectUpstream();
            if (u2.found) {
                detected = u2.endpoint;
                label = u2.label;
                found = true;
                r->socksDetected = detected;
            }
            g_autoEnsureBackoffUntil = 0;
        } else {
            g_autoEnsureBackoffUntil = GetTickCount64() + 60000;   // 失败后退避 60 秒，避免反复杀/拉起
        }
    }

    // 全局代理接管检测：系统代理开着 / TUN 网卡 Up 时，未拖入 NetPen 的应用也会走全局代理，按进程隔离失效
    std::wstring extraTake;
    TakeoverInfo ti;
    if (DetectTakeover(&ti)) {
        bool killed = false;
        // 注意：探测端口耗时数秒，这里要在「动手前」重新读一次勾选框，避免用扫描开始时的旧状态误关系统代理
        bool autoKillProxy = IsDlgButtonChecked(hwnd, IDC_CHK_AUTOKILLPROXY) == BST_CHECKED;
        if (ti.sysProxy && autoKillProxy) {
            if (DisableSystemProxy()) { ti.sysProxy = false; killed = true; }
        }
        std::wstring d;
        if (ti.sysProxy) d += L"系统代理已开启(" + ti.proxyServer + L")";
        if (ti.tunUp) { if (!d.empty()) d += L"、"; d += L"TUN 虚拟网卡已启用"; }
        if (!d.empty())
            extraTake = L"｜ ⚠ 检测到全局代理接管：" + d + L" → 按进程隔离已失效，未拖入的应用也会走全局代理";
        else if (killed)
            extraTake = L"｜ 检测到系统代理被开启，已自动关闭（恢复按进程隔离）";
    }

    if (!g_automatic) {
        r->note = found ? L"检测到上游 " + Utf8ToWide(detected) + L"（" + label + L"）" : L"尚未检测到本地上游";
        r->note += extraTake;
        PostMessageW(hwnd, WM_APP_AUTO, 0, (LPARAM)r);
        return;
    }
    if (!IsElevated()) {
        // 非管理员：只做检测并回填输入框（读配置/探测端口不需要管理员），不碰服务
        if (found) r->note = L"已检测到上游 " + Utf8ToWide(detected) + L"（" + label + L"）｜ 未以管理员身份运行，无法自动启停服务";
        else r->note = L"未以管理员身份运行，无法自动安装服务";
        r->note += extraTake;
        if (!accNote.empty()) r->note += L"｜" + accNote;
        PostMessageW(hwnd, WM_APP_AUTO, 0, (LPARAM)r);
        return;
    }
    std::string state = GetServiceState();
    if (state == "Running") {
        std::string cur = GetServiceSocksArg();
        if (found && g_manualSocks == 0 && !cur.empty() && cur != detected) {
            // 探测到的上游和服务当前配置不一致：自动更新服务配置（会短暂重启服务）
            std::string msg;
            bool ok = InstallService(detected, user, pass, &msg);
            r->ok = ok;
            if (ok) r->note = L"已自动切换上游为 " + Utf8ToWide(detected) + L"（" + label + L"）";
            else r->note = L"自动切换上游失败：" + Utf8ToWide(msg);
        } else if (found && !cur.empty() && cur == detected) {
            r->note = L"已连接 · 上游 " + Utf8ToWide(cur) + L"（" + label + L"）";
        } else if (found) {
            r->note = L"已连接 · 检测到 " + Utf8ToWide(detected) + L"（" + label + L"），当前服务仍用 " + Utf8ToWide(cur);
        } else {
            r->note = L"已连接";
        }
    } else if (state == "Stopped") {
        std::string msg;
        bool ok = StartServiceByName(&msg);
        r->ok = ok;
        r->note = L"服务已停止，自动启动：" + Utf8ToWide(msg);
    } else if (state == "NotInstalled") {
        std::string s = found ? detected : (socksEdit.empty() ? "127.0.0.1:7890" : socksEdit);
        std::string msg;
        bool ok = InstallService(s, user, pass, &msg);
        r->ok = ok;
        if (ok) r->note = L"已安装并请求启动服务 · 上游 " + Utf8ToWide(s) + (found ? (L"（" + label + L"）") : L"（默认，未发现本地 SOCKS5）");
        else r->note = L"自动安装失败：" + Utf8ToWide(msg);
    } else {
        r->note = L"服务状态：" + Utf8ToWide(state);
    }
    r->note += extraTake;
    if (!accNote.empty()) r->note += L"｜" + accNote;
    PostMessageW(hwnd, WM_APP_AUTO, 0, (LPARAM)r);
}

static void AutoTick(HWND hwnd)
{
    if(g_preview || (!g_automatic && !IsDlgButtonChecked(hwnd,IDC_CHK_AUTOKILLPROXY))) return;
    if (GetTickCount64() < g_autoBackoffUntil) return;
    if (InterlockedCompareExchange(&g_autoBusy, 1, 0) != 0) return;
    std::string socks = Trim(WideToUtf8(GetCtlText(hwnd, IDC_EDIT_SOCKS)));
    std::string user = Trim(WideToUtf8(GetCtlText(hwnd, IDC_EDIT_USER)));
    std::string pass = WideToUtf8(GetCtlText(hwnd, IDC_EDIT_PASS));
    std::thread([hwnd, socks, user, pass]() { AutoWorker(hwnd, socks, user, pass); }).detach();
}

// ---------------- 基础工具 ----------------

static std::string WideToUtf8(const std::wstring& w)
{
    if (w.empty()) return "";
    int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), NULL, 0, NULL, NULL);
    std::string s(n, 0);
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, NULL, NULL);
    return s;
}

static std::wstring Utf8ToWide(const std::string& s)
{
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), NULL, 0);
    std::wstring w(n, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}

static bool ReadFileAll(const std::wstring& path, std::string* out)
{
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    out->clear();
    char buf[8192];
    DWORD r = 0;
    BOOL ok;
    while ((ok=ReadFile(h, buf, sizeof(buf), &r, NULL)) && r > 0) out->append(buf, r);
    CloseHandle(h);
    return ok!=FALSE;
}

static bool WriteFileAll(const std::wstring& path, const std::string& data, DWORD creation = CREATE_ALWAYS)
{
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, NULL, creation, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD w = 0;
    BOOL ok = WriteFile(h, data.data(), (DWORD)data.size(), &w, NULL);
    CloseHandle(h);
    return ok && w == data.size();
}

static std::string ReadFileTail(const std::wstring& path, int maxLines)
{
    if(maxLines<=0) return "";
    HANDLE file=CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,
                            NULL,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,NULL);
    if(file==INVALID_HANDLE_VALUE) return "";
    LARGE_INTEGER end{};
    if(!GetFileSizeEx(file,&end)){CloseHandle(file);return "";}
    std::string out;
    int left=maxLines;
    while(end.QuadPart>0 && left>0) {
        char buf[16384];
        DWORD n=(DWORD)(std::min)(end.QuadPart,(LONGLONG)sizeof(buf)),got=0;
        end.QuadPart-=n;
        if(!SetFilePointerEx(file,end,NULL,FILE_BEGIN)||!ReadFile(file,buf,n,&got,NULL)||got!=n)break;
        int i=(int)n;
        if(out.empty() && buf[n-1]=='\n') --i;
        while(i>0 && left>0) if(buf[--i]=='\n') --left;
        int begin=left?0:i+1;
        out.insert(0,buf+begin,n-begin);
    }
    CloseHandle(file);
    return out;
}

static std::string LowerAscii(std::string s)
{
    for (char& c : s) if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
    return s;
}

static std::string Trim(const std::string& s)
{
    size_t a = 0, b = s.size();
    while (a < b && (s[a] == ' ' || s[a] == '\t' || s[a] == '\r' || s[a] == '\n')) ++a;
    while (b > a && (s[b - 1] == ' ' || s[b - 1] == '\t' || s[b - 1] == '\r' || s[b - 1] == '\n')) --b;
    return s.substr(a, b - a);
}

static std::wstring GetCtlText(HWND hwnd, int id)
{
    HWND c = GetDlgItem(hwnd, id);
    if (!c) return L"";
    int len = GetWindowTextLengthW(c);
    std::wstring s(len + 1, 0);
    GetWindowTextW(c, &s[0], len + 1);
    s.resize(len);
    return s;
}

#include "../shared/Validation.h"
#include "../shared/RuleFile.h"

// ---------------- 控制管道 ----------------

#include "../shared/PipeClient.h"

static bool PipeCall(const std::string& cmd, std::string* out)
{
    if (g_preview) return false;
    const DWORD timeout=cmd=="reload"?3000:cmd=="bye"?500:1500;
    return RequestRelay(kPipeName,cmd,out,timeout);
}

// 客户端心跳：告诉 NetPenRelay 服务「NetPenApp 正在运行」。
// 服务端启用客户端在线门闩后，超过 12 秒收不到 alive 心跳就会把命中 proxy 规则的进程断网（防直连泄漏）。
static void ClientHeartbeatTick()
{
    std::thread([]() {
        std::string out;
        PipeCall("alive", &out);
    }).detach();
}

// ---------------- 服务控制 ----------------

static std::string SvcStateName(DWORD st)
{
    switch (st) {
    case SERVICE_RUNNING: return "Running";
    case SERVICE_STOPPED: return "Stopped";
    case SERVICE_START_PENDING: return "StartPending";
    case SERVICE_STOP_PENDING: return "StopPending";
    case SERVICE_PAUSED: return "Paused";
    default: return "Unknown";
    }
}

static std::string GetServiceState()
{
    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if (!scm) return "Error";
    std::string res = "Error";
    SC_HANDLE svc = OpenServiceW(scm, kSvcName, SERVICE_QUERY_STATUS);
    if (!svc && GetLastError()==ERROR_SERVICE_DOES_NOT_EXIST) res="NotInstalled";
    if (svc) {
        SERVICE_STATUS_PROCESS ssp;
        DWORD need = 0;
        if (QueryServiceStatusEx(svc, SC_STATUS_PROCESS_INFO, (LPBYTE)&ssp, sizeof(ssp), &need))
            res = SvcStateName(ssp.dwCurrentState);
        CloseServiceHandle(svc);
    }
    CloseServiceHandle(scm);
    return res;
}

static std::string ExtractSocks(const wchar_t* command) {
    if(!command || !command[0])return "";
    int count=0;LPWSTR *args=CommandLineToArgvW(command,&count);
    if(!args)return "";
    std::string result;
    for(int i=1;i+1<count;++i) {
        const std::wstring arg=args[i];
        if(arg==L"--socks5"){result=WideToUtf8(args[++i]);}
        else if(arg==L"--socks5-user"||arg==L"--socks5-pass"||arg==L"--rules"||
                arg==L"--stats-file"||arg==L"--log-file"||arg==L"--audit-file"||
                arg==L"--audit-max-mb"||arg==L"--audit-keep") ++i;
    }
    LocalFree(args);
    return result;
}

// 读取服务配置里当前的 --socks5 参数值（用于比较探测结果与服务实际使用的上游）
static std::string GetServiceSocksArg()
{
    std::string res;
    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if (!scm) return res;
    SC_HANDLE svc = OpenServiceW(scm, kSvcName, SERVICE_QUERY_CONFIG);
    if (svc) {
        DWORD need = 0;
        QueryServiceConfigW(svc, NULL, 0, &need);
        if (need > 0) {
            std::vector<char> buf(need);
            if (QueryServiceConfigW(svc, (LPQUERY_SERVICE_CONFIGW)buf.data(), need, &need)) {
                res=ExtractSocks(((LPQUERY_SERVICE_CONFIGW)buf.data())->lpBinaryPathName);
            }
        }
        CloseServiceHandle(svc);
    }
    CloseServiceHandle(scm);
    return res;
}

static bool StartServiceByName(std::string* msg)
{
    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if (!scm) { *msg = "打开服务管理器失败（需要管理员权限）"; return false; }
    SC_HANDLE svc = OpenServiceW(scm, kSvcName, SERVICE_START | SERVICE_QUERY_STATUS);
    if (!svc) { *msg = GetLastError()==ERROR_SERVICE_DOES_NOT_EXIST?"服务未安装，请先安装服务":"无法访问服务，请检查权限"; CloseServiceHandle(scm); return false; }
    BOOL ok = StartServiceW(svc, 0, NULL);
    DWORD e = GetLastError();
    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    if (!ok && e != ERROR_SERVICE_ALREADY_RUNNING) {
        char b[128]; sprintf_s(b, "启动失败（错误码 %lu）", e); *msg = b; return false;
    }
    *msg = "启动请求已提交，请查看顶部服务状态。";
    return true;
}

static bool StopServiceByName(std::string* msg)
{
    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if (!scm) { *msg = "打开服务管理器失败（需要管理员权限）"; return false; }
    SC_HANDLE svc = OpenServiceW(scm, kSvcName, SERVICE_STOP | SERVICE_QUERY_STATUS);
    if (!svc) { *msg = GetLastError()==ERROR_SERVICE_DOES_NOT_EXIST?"服务未安装":"无法访问服务，请检查权限"; CloseServiceHandle(scm); return false; }
    SERVICE_STATUS ss;
    BOOL ok = ControlService(svc, SERVICE_CONTROL_STOP, &ss);
    DWORD e = GetLastError();
    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    if (!ok && e != ERROR_SERVICE_NOT_ACTIVE) {
        char b[128]; sprintf_s(b, "停止失败（错误码 %lu）", e); *msg = b; return false;
    }
    *msg = "停止请求已提交，请查看顶部服务状态。";
    return true;
}

static bool UninstallService(std::string* msg)
{
    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if (!scm) { *msg = "打开服务管理器失败（需要管理员权限）"; return false; }
    SC_HANDLE svc = OpenServiceW(scm, kSvcName, SERVICE_STOP | SERVICE_QUERY_STATUS | DELETE);
    if (!svc) { *msg = GetLastError()==ERROR_SERVICE_DOES_NOT_EXIST?"服务未安装":"无法访问服务，请检查权限"; CloseServiceHandle(scm); return false; }
    SERVICE_STATUS ss;
    ControlService(svc, SERVICE_CONTROL_STOP, &ss);
    Sleep(500);
    BOOL ok = DeleteService(svc);
    DWORD e = GetLastError();
    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    if (!ok && e != ERROR_SERVICE_MARKED_FOR_DELETE) {
        char b[128]; sprintf_s(b, "卸载失败（错误码 %lu）", e); *msg = b; return false;
    }
    *msg = "服务已卸载";
    return true;
}

static bool InstallService(const std::string& socks, const std::string& user, const std::string& pass, std::string* msg)
{
    if (g_preview) return false;
    if(!CheckSocks(socks,user,pass,msg)) return false;
    const DWORD attr=GetFileAttributesW((g_exeDir+L"\\NetPenRelay.exe").c_str());
    if (attr==INVALID_FILE_ATTRIBUTES || (attr&FILE_ATTRIBUTE_DIRECTORY)) {
        *msg="未找到同目录下的 NetPenRelay.exe，请完整解压后再试。";return false;
    }
    CreateDirectoryW(g_dataDir.c_str(), NULL);
    if (GetFileAttributesW(g_rulesPath.c_str()) == INVALID_FILE_ATTRIBUTES) {
        std::string sample =
            "# NetPen 规则表（UTF-8，每行一条，先匹配先生效，未命中 = direct）\n"
            "# 格式：<exe名或完整路径> proxy <端口> | block | direct\n"
            "# 可选域名策略（写在规则表里，仅 proxy 规则生效；子进程继承父进程规则）：\n"
            "# @default deny                    未匹配域名的默认动作: allow|deny|ask|direct（默认 allow）\n"
            "# @ask-timeout 10                  ask 等待秒数（1-60，到期默认拒绝）\n"
            "# @template codex codex.exe        内置常用域名白名单模板: codex|claude|cursor\n"
            "# @domain codex.exe *.openai.com allow   域名规则: <exe|*> <pattern> allow|deny|ask|direct\n"
            "# 规则文件变更后约 2 秒自动热加载；未写 @ 指令时行为与旧版完全一致。\n"
            "# 先把下面的示例改成你自己的程序：\n"
            "NetPenRelay.exe direct\n"
            "# game.exe block\n"
            "# \"C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe\" direct\n";
        if (!WriteFileAll(g_rulesPath, sample, CREATE_NEW)) { *msg="无法创建初始规则文件";return false; }
    }
    std::string disk, err;
    if(!ReadFileAll(g_rulesPath,&disk)) {
        *msg="无法读取规则文件，未更改服务配置。";return false;
    }
    if(!ValidateRules(disk,&err)) {
        *msg="磁盘规则无效，未更改服务配置。\n"+err;return false;
    }
    std::wstring bin = L"\"" + g_exeDir + L"\\NetPenRelay.exe\" --service --rules \"" + g_rulesPath +
                       L"\" --socks5 " + QuoteArg(socks) +
                       L" --stats-file \"" + g_statsPath + L"\" --log-file \"" + g_logPath +
                       L"\" --audit-file \"" + g_dataDir + L"\\audit.jsonl\" --verbose";
    if (!user.empty()) {
        bin += L" --socks5-user " + QuoteArg(user);
        if (!pass.empty()) bin += L" --socks5-pass " + QuoteArg(pass);
    }
    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_ALL_ACCESS);
    if (!scm) { *msg = "打开服务管理器失败（需要以管理员身份运行本程序）"; return false; }
    SC_HANDLE svc = CreateServiceW(scm, kSvcName, L"NetPen Relay (per-process network isolation)",
                                   SERVICE_ALL_ACCESS, SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START,
                                   SERVICE_ERROR_NORMAL, bin.c_str(), NULL, NULL, NULL, NULL, NULL);
    if (!svc) {
        DWORD e = GetLastError();
        if (e == ERROR_SERVICE_EXISTS) {
            svc = OpenServiceW(scm, kSvcName, SERVICE_CHANGE_CONFIG | SERVICE_START | SERVICE_STOP | SERVICE_QUERY_STATUS);
            if (svc) {
                if (!ChangeServiceConfigW(svc, SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START, SERVICE_ERROR_NORMAL,
                                          bin.c_str(), NULL, NULL, NULL, NULL, NULL, L"NetPen Relay (per-process network isolation)")) {
                    e = GetLastError();
                    CloseServiceHandle(svc); CloseServiceHandle(scm);
                    char b[128]; sprintf_s(b, "更新服务配置失败（错误码 %lu）", e); *msg = b; return false;
                }
                // 配置已更新：若服务正在运行，先停掉旧进程，下面再重新启动以加载新参数
                SERVICE_STATUS_PROCESS ssp;
                DWORD need = 0;
                if (QueryServiceStatusEx(svc, SC_STATUS_PROCESS_INFO, (LPBYTE)&ssp, sizeof(ssp), &need) &&
                    ssp.dwCurrentState != SERVICE_STOPPED) {
                    SERVICE_STATUS ss;
                    ControlService(svc, SERVICE_CONTROL_STOP, &ss);
                    bool stopped=false;
                    for (int i = 0; i < 60; ++i) {
                        Sleep(100);
                        if (QueryServiceStatusEx(svc, SC_STATUS_PROCESS_INFO, (LPBYTE)&ssp, sizeof(ssp), &need) &&
                            ssp.dwCurrentState == SERVICE_STOPPED) {stopped=true;break;}
                    }
                    if(!stopped) {
                        CloseServiceHandle(svc);CloseServiceHandle(scm);
                        *msg="服务配置已更新，但旧服务未停止，尚未应用新配置。"; return false;
                    }
                }
            }
        }
        if (!svc) {
            CloseServiceHandle(scm);
            char b[128]; sprintf_s(b, "创建服务失败（错误码 %lu）", e); *msg = b; return false;
        }
    }
    SC_ACTION act;
    act.Type = SC_ACTION_RESTART;
    act.Delay = 5000;
    SERVICE_FAILURE_ACTIONSW fa;
    memset(&fa, 0, sizeof(fa));
    fa.dwResetPeriod = 86400;
    fa.cActions = 1;
    fa.lpsaActions = &act;
    ChangeServiceConfig2W(svc, SERVICE_CONFIG_FAILURE_ACTIONS, &fa);

    BOOL started = StartServiceW(svc, 0, NULL);
    DWORD se = GetLastError();
    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    if (!started) {
        *msg="服务已安装，启动状态未确认。错误码 "+std::to_string(se);
        return false;
    }
    WriteExtensionProxyPolicy(socks, false);
    *msg = "服务已安装，启动请求已提交。";
    return true;
}


// ---------------- 统计 JSON 解析 ----------------

struct PStat {
    std::wstring exe;
    unsigned long long v[8]; // tcp, proxied, blocked, udp, conns, active, up, down
};

static unsigned long long NumField(const std::string& obj, const char* key)
{
    std::string pat = std::string("\"") + key + "\"";
    size_t p = obj.find(pat);
    if (p == std::string::npos) return 0;
    p = obj.find(':', p + pat.size());
    if (p == std::string::npos) return 0;
    return _strtoui64(obj.c_str() + p + 1, NULL, 10);
}

static std::string StrField(const std::string& obj, const char* key)
{
    std::string pat = std::string("\"") + key + "\"";
    size_t p = obj.find(pat);
    if (p == std::string::npos) return "";
    p = obj.find(':', p + pat.size());
    if (p == std::string::npos) return "";
    p = obj.find('"', p);
    if (p == std::string::npos) return "";
    std::string out;
    for (size_t i = p + 1; i < obj.size(); ++i) {
        char c = obj[i];
        if (c == '\\' && i + 1 < obj.size()) { out += obj[++i]; continue; }
        if (c == '"') break;
        out += c;
    }
    return out;
}

static void ParseStatsJson(const std::string& j, std::vector<PStat>* out)
{
    out->clear();
    size_t start = j.find("\"processes\"");
    if (start == std::string::npos) return;
    size_t pos = start;
    while ((pos = j.find('{', pos)) != std::string::npos) {
        size_t end=std::string::npos;
        bool quoted=false;
        for(size_t k=pos+1;k<j.size();++k) {
            if(quoted && j[k]=='\\') {++k;continue;}
            if(j[k]=='"')quoted=!quoted;
            if(!quoted && j[k]=='}'){end=k;break;}
        }
        if (end == std::string::npos) break;
        std::string obj = j.substr(pos, end - pos + 1);
        PStat s;
        s.exe = Utf8ToWide(StrField(obj, "exe"));
        s.v[0] = NumField(obj, "tcpPkts");
        s.v[1] = NumField(obj, "proxiedPkts");
        s.v[2] = NumField(obj, "blockedPkts");
        s.v[3] = NumField(obj, "udpDropped");
        s.v[4] = NumField(obj, "conns");
        s.v[5] = NumField(obj, "activeConns");
        s.v[6] = NumField(obj, "upBytes");
        s.v[7] = NumField(obj, "downBytes");
        out->push_back(s);
        pos = end + 1;
    }
}

static std::wstring FmtBytes(unsigned long long n)
{
    wchar_t b[64];
    if (n < 1024) swprintf_s(b, L"%llu B", n);
    else if (n < 1048576) swprintf_s(b, L"%.1f KB", n / 1024.0);
    else if(n<1073741824ULL) swprintf_s(b, L"%.1f MB", n / 1048576.0);
    else swprintf_s(b, L"%.2f GB", n / 1073741824.0);
    return b;
}

// ---------------- 进程图标（统计列表每行显示对应 exe 的小图标） ----------------

// 快照当前所有进程：小写 exe 名 -> 完整路径（用于取图标；取不到路径时退回通用 exe 图标）
static std::map<std::wstring, std::wstring> SnapshotExePaths()
{
    std::map<std::wstring, std::wstring> m;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return m;
    PROCESSENTRY32W pe;
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(snap, &pe)) {
        do {
            std::wstring key = LowerW(pe.szExeFile);
            if (m.find(key) != m.end()) continue;
            HANDLE hp = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
            if (!hp) continue;
            wchar_t path[MAX_PATH] = L"";
            DWORD len = MAX_PATH;
            if (QueryFullProcessImageNameW(hp, 0, path, &len) && len > 0) m[key] = std::wstring(path, len);
            CloseHandle(hp);
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    return m;
}

static int ExeIconIndexByPath(const std::wstring& exe, const std::wstring& pathIn)
{
    if (!g_statsIcons) return -1;
    std::wstring key = LowerW(exe);
    auto it = g_iconIndex.find(key);
    if (it != g_iconIndex.end()) return it->second;
    std::wstring path = pathIn;
    SHFILEINFOW sfi;
    memset(&sfi, 0, sizeof(sfi));
    DWORD flags = SHGFI_ICON | SHGFI_SMALLICON;
    const wchar_t* target = path.empty() ? L"file.exe" : path.c_str();
    if (path.empty()) flags |= SHGFI_USEFILEATTRIBUTES;
    int idx = -1;
    if (SHGetFileInfoW(target, FILE_ATTRIBUTE_NORMAL, &sfi, sizeof(sfi), flags) && sfi.hIcon) {
        idx = ImageList_AddIcon(g_statsIcons, sfi.hIcon);
        DestroyIcon(sfi.hIcon);
    }
    // 路径暂时取不到（进程刚退出等）时不缓存，下次刷新再试
    if (!path.empty() || idx >= 0) g_iconIndex[key] = idx;
    return idx;
}

static int ExeIconIndex(const std::wstring& exe, const std::map<std::wstring, std::wstring>& paths)
{
    std::wstring key = LowerW(exe);
    auto pit = paths.find(key);
    return ExeIconIndexByPath(exe, pit == paths.end() ? L"" : pit->second);
}

// ---------------- 界面刷新 ----------------

struct RefreshResult {
    std::string svc;
    bool pipeOk;
    std::string statsJson;
    std::string logTail;
    std::map<std::wstring,std::wstring> exePaths;
};

static void RefreshWorker(HWND hwnd)
{
    RefreshResult* r = new RefreshResult();
    if(g_preview) {
        r->svc="Offline"; r->pipeOk=true;
        r->logTail="[preview] 离线预览已启动，未连接真实服务。\r\n[preview] 演示规则已载入。\r\n";
        r->statsJson=R"json({"processes":[
            {"exe":"browser.exe","tcpPkts":16428,"proxiedPkts":12489,"blockedPkts":0,"udpDropped":14,"conns":192,"activeConns":9,"upBytes":14299361,"downBytes":739409566},
            {"exe":"sync.exe","tcpPkts":8073,"proxiedPkts":5091,"blockedPkts":0,"udpDropped":2,"conns":78,"activeConns":4,"upBytes":43828163,"downBytes":526104747},
            {"exe":"update.exe","tcpPkts":321,"blockedPkts":321,"udpDropped":20,"conns":0,"activeConns":0},
            {"exe":"editor.exe","tcpPkts":2906,"conns":45,"activeConns":3,"upBytes":4177721,"downBytes":32107864},
            {"exe":"notes.exe","tcpPkts":1687,"conns":32,"activeConns":1,"upBytes":5734411,"downBytes":9934112},
            {"exe":"photos.exe","tcpPkts":703,"conns":27,"activeConns":2,"upBytes":1354023,"downBytes":23980443},
            {"exe":"music.exe","tcpPkts":396,"conns":15,"activeConns":1,"upBytes":185623,"downBytes":12914426},
            {"exe":"calendar.exe","tcpPkts":209,"conns":12,"activeConns":0,"upBytes":465891,"downBytes":594102},
            {"exe":"terminal.exe","tcpPkts":56,"conns":2,"activeConns":1,"upBytes":39788,"downBytes":31837}
        ]})json";
        PostMessageW(hwnd,WM_APP_REFRESH,0,(LPARAM)r);
        return;
    }
    r->svc = GetServiceState();
    std::string stats;
    r->pipeOk = PipeCall("statsjson", &stats);
    r->pipeOk = r->pipeOk && stats.find("\"processes\"")!=stats.npos && stats.find(']')!=stats.npos;
    if(r->pipeOk)r->exePaths=SnapshotExePaths();
    r->statsJson = std::move(stats);
    r->logTail = ReadFileTail(g_logPath, 200);
    PostMessageW(hwnd, WM_APP_REFRESH, 0, (LPARAM)r);
}

static std::wstring CanonicalizeRulesText(const std::wstring&);
static void UpdateEditor(HWND);
static void LoadFirstRules(HWND hwnd) {
    if(g_preview || g_diskExists || g_dirty || g_readError || !GetCtlText(hwnd,IDC_EDIT_RULES).empty())return;
    std::string data;
    if(!ReadFileAll(g_rulesPath,&data))return;
    g_disk=Utf8ToWide(data);
    if(g_disk.find(L'\0')!=g_disk.npos || WideToUtf8(g_disk)!=data) {g_readError=true;return;}
    g_diskExists=true;
    g_lastSaved=CanonicalizeRulesText(g_disk);
    SetDlgItemTextW(hwnd,IDC_EDIT_RULES,g_lastSaved.c_str());
    UpdateEditor(hwnd);
}
static std::vector<PStat> g_statRows;
static std::map<std::wstring,std::wstring> g_exePaths;
// Filtering is local and never changes the rule table or the four global counters.
static void FillStats(HWND hwnd,bool keepScroll) {
    auto lv=GetDlgItem(hwnd,IDC_LIST_STATS);
    if(!lv)return;
    const bool drawing=(GetWindowLongPtrW(lv,GWL_STYLE)&WS_VISIBLE)!=0;
    if(drawing)SendMessageW(lv,WM_SETREDRAW,FALSE,0);
    int top=keepScroll?ListView_GetTopIndex(lv):0;
    int selection=ListView_GetNextItem(lv,-1,LVNI_SELECTED);
    wchar_t selected[512]={};
    if(selection>=0) ListView_GetItemText(lv,selection,0,selected,512);
    ListView_DeleteAllItems(lv);
    int row=0;
    auto insert=[&](const PStat& item,bool summary) {
        LVITEMW it={};it.mask=LVIF_TEXT|LVIF_IMAGE;it.iItem=row;
        it.pszText=const_cast<wchar_t*>(item.exe.c_str());
        it.iImage=summary||g_preview?I_IMAGENONE:ExeIconIndex(item.exe,g_exePaths);
        ListView_InsertItem(lv,&it);
        if(!summary && selection>=0 && item.exe==selected)
            ListView_SetItemState(lv,row,LVIS_SELECTED|LVIS_FOCUSED,LVIS_SELECTED|LVIS_FOCUSED);
        for(int i=0;i<8;++i){
            std::wstring val=i>=6?FmtBytes(item.v[i]):std::to_wstring(item.v[i]);
            ListView_SetItemText(lv,row,i+1,&val[0]);
        }
        ++row;
    };
    PStat sum={};
    for(const auto& item:g_statRows){
        if(!g_filter.empty() && LowerW(item.exe).find(g_filter)==std::wstring::npos)continue;
        for(int k=0;k<8;++k)sum.v[k]+=item.v[k];
        insert(item,false);
    }
    if(row) {
        sum.exe=L"合计 ("+std::to_wstring(row)+L" 个进程)";
        insert(sum,true);
        if(top>0)ListView_Scroll(lv,0,D(35)*(std::min)(top,row-1));
    }
    if(drawing)SendMessageW(lv,WM_SETREDRAW,TRUE,0);
    InvalidateRect(lv,NULL,TRUE);
}
static void ApplyRefresh(HWND hwnd, RefreshResult* r)
{
    g_state=StateLabel(r->svc);g_pipe=r->pipeOk;
    LoadFirstRules(hwnd);
    if(!g_preview && g_admin) {
        EnableWindow(GetDlgItem(hwnd,IDC_BTN_STOP),r->svc=="Running");
        EnableWindow(GetDlgItem(hwnd,IDC_BTN_START),r->svc=="Stopped");
        EnableWindow(GetDlgItem(hwnd,IDC_BTN_UNINSTALL),r->svc!="NotInstalled");
    }
    EnableWindow(GetDlgItem(hwnd,IDC_BTN_RELOAD),!g_preview && g_pipe && !g_dirty && !g_readError);
    g_exePaths=std::move(r->exePaths);
    if(g_grouped&&g_page==HOME&&!g_preview){
        for(int i=0;i<2;++i)InvalidateRect(GetDlgItem(hwnd,GROUP_PROXY+i),NULL,FALSE);
    }
    g_statRows.clear();
    if(g_pipe) {
        ParseStatsJson(r->statsJson,&g_statRows);
        std::sort(g_statRows.begin(),g_statRows.end(),[](const PStat& a,const PStat& b) {
            if(a.v[1]!=b.v[1])return a.v[1]>b.v[1];
            if(a.v[2]!=b.v[2])return a.v[2]>b.v[2];
            if(a.v[0]!=b.v[0])return a.v[0]>b.v[0];
            return a.exe<b.exe;
        });
        unsigned long long up=0,down=0,active=0;
        for(const auto& item:g_statRows){up+=item.v[6];down+=item.v[7];active+=item.v[5];}
        g_metrics[0]=std::to_wstring(g_statRows.size());g_metrics[1]=std::to_wstring(active);
        g_metrics[2]=FmtBytes(up);g_metrics[3]=FmtBytes(down);
    } else for(auto& m:g_metrics)m=L"—";
    FillStats(hwnd,true);
    InvalidateRect(hwnd,NULL,FALSE);
    // 日志（仅内容变化时更新，更新后滚到底部）
    if (!g_logPaused && r->logTail != g_lastLog) {
        g_lastLog = r->logTail;
        HWND ed = GetDlgItem(hwnd, IDC_EDIT_LOG);
        if (ed) {
            SetWindowTextW(ed, CanonicalizeRulesText(Utf8ToWide(r->logTail)).c_str());
            int len = GetWindowTextLengthW(ed);
            SendMessageW(ed, EM_SETSEL, len, len);
            SendMessageW(ed, EM_SCROLLCARET, 0, 0);
        }
    }
}

static void RefreshNow(HWND hwnd)
{
    if (InterlockedCompareExchange(&g_refreshing, 1, 0) == 0) {
        std::thread([hwnd]() { RefreshWorker(hwnd); }).detach();
    }
}


// ---------------- 动作 ----------------

static void ShowResult(HWND hwnd, const std::string& msg, bool ok)
{
    std::wstring w = Utf8ToWide(msg);
    MessageBoxW(hwnd, w.c_str(), L"NetPen", MB_OK | (ok ? MB_ICONINFORMATION : MB_ICONWARNING));
}

static bool SaveRulesText(HWND hwnd, const std::wstring& text, std::string* msgOut)
{
    std::wstring lf=CanonicalizeRulesText(text);
    lf.erase(std::remove(lf.begin(),lf.end(),L'\r'),lf.end());
    const std::string body=WideToUtf8(lf);
    std::string err;
    if (!ValidateRules(body, &err)) { *msgOut = "规则未保存：" + err; return false; }
    if(g_preview) {
        g_lastSaved=text;g_dirty=false;InvalidateRect(hwnd,NULL,FALSE);
        *msgOut="预览规则校验通过，未写入磁盘。";return true;
    }
    std::string current;
    bool exists=ReadFileAll(g_rulesPath,&current);
    if(g_readError || (!exists && GetFileAttributesW(g_rulesPath.c_str())!=INVALID_FILE_ATTRIBUTES)) {
        *msgOut="原文件读取失败，已取消写入。请检查文件编码和访问权限。";return false;
    }
    if(exists!=g_diskExists || (exists && current!=WideToUtf8(g_disk))) {
        if(MessageBoxW(hwnd,L"磁盘上的规则已被修改。确定用编辑器中的内容覆盖吗？",L"规则冲突",MB_YESNO|MB_DEFBUTTON2|MB_ICONWARNING)!=IDYES) {
            *msgOut="已保留磁盘上的规则。";return false;
        }
    }
    if(!exists) CreateDirectoryW(g_dataDir.c_str(),NULL);
    const auto expected = np_rules::Revision(exists, current);
    if (expected.empty()) { *msgOut="无法核对规则版本，取消保存。"; return false; }
    if (!np_rules::Commit(g_rulesPath,body,expected,msgOut)) return false;
    g_disk=Utf8ToWide(body);g_diskExists=true;g_lastSaved=text;g_dirty=false;InvalidateRect(hwnd,NULL,FALSE);
    std::string rel;
    if (PipeCall("reload", &rel)) {
        std::string t = Trim(rel);
        bool ok = t.rfind("ok", 0) == 0;
        *msgOut = (ok ? "规则已保存并生效。" : "规则已保存，但热加载失败：") + t;
        return ok;
    }
    *msgOut = "规则已保存，控制管道未连接，尚未确认生效。";
    return true;
}

static bool SaveRulesText(HWND hwnd, const std::wstring& text, std::string* msgOut);   // fwd
static std::wstring CanonicalizeRulesText(const std::wstring& cur);

static void DoSaveRules(HWND hwnd)
{
    std::wstring text = GetCtlText(hwnd, IDC_EDIT_RULES);
    text = CanonicalizeRulesText(text);
    std::string msg;
    bool ok = SaveRulesText(hwnd, text, &msg);
    UpdateEditor(hwnd);
    ShowResult(hwnd, msg, ok);
    RefreshNow(hwnd);
}

static void ReadEditorAgain(HWND hwnd) {
    if(g_dirty && MessageBoxW(hwnd,L"重新读取会放弃尚未保存的修改。确定继续吗？",L"分流规则",
                              MB_YESNO|MB_ICONWARNING|MB_DEFBUTTON2)!=IDYES)return;
    if(!g_preview) {
        std::string data;
        if(!ReadFileAll(g_rulesPath,&data)){
            ShowResult(hwnd,"原文件不存在或无法读取，已保留编辑器内容。",false);return;
        }
        std::wstring decoded=Utf8ToWide(data);
        if(decoded.find(L'\0')!=decoded.npos || WideToUtf8(decoded)!=data){
            ShowResult(hwnd,"规则文件包含无效字符，请检查 UTF-8 编码。",false);return;
        }
        g_disk=decoded;g_diskExists=true;
        if(g_readError)g_autoNote.clear();
        g_readError=false;g_lastSaved=CanonicalizeRulesText(decoded);
    }
    SetDlgItemTextW(hwnd,IDC_EDIT_RULES,g_lastSaved.c_str());
    UpdateEditor(hwnd);
    SetFocus(GetDlgItem(hwnd,g_grouped?GROUP_PROXY:IDC_EDIT_RULES));
}

// ---------------- 拖放：解析快捷方式 / exe 并自动写入规则 ----------------

static std::wstring BaseNameW(const std::wstring& p)
{
    size_t s = p.find_last_of(L"\\/");
    return s == std::wstring::npos ? p : p.substr(s + 1);
}

static std::wstring LowerW(std::wstring s)
{
    for (wchar_t& c : s) if (c >= L'A' && c <= L'Z') c = (wchar_t)(c - L'A' + L'a');
    return s;
}

// 解析 .lnk：取目标路径和参数（通过 IShellLinkW）
static bool ResolveLnk(const std::wstring& lnkPath, std::wstring* target, std::wstring* args)
{
    target->clear();
    args->clear();
    IShellLinkW* psl = NULL;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, IID_IShellLinkW, (void**)&psl)) || !psl) return false;
    bool ok = false;
    IPersistFile* ppf = NULL;
    if (SUCCEEDED(psl->QueryInterface(IID_IPersistFile, (void**)&ppf)) && ppf) {
        if (SUCCEEDED(ppf->Load(lnkPath.c_str(), STGM_READ))) {
            wchar_t buf[MAX_PATH * 2] = L"";
            if (SUCCEEDED(psl->GetPath(buf, MAX_PATH * 2, NULL, SLGP_RAWPATH)) && buf[0]) { *target = buf; ok = true; }
            wchar_t abuf[1024] = L"";
            if (SUCCEEDED(psl->GetArguments(abuf, 1024))) *args = abuf;
            if (!ok) {
                // 有些快捷方式（如 UWP / shell:AppsFolder）GetPath 拿不到，退回解析参数里的 shell: 目标
                IShellItem* psi = NULL;
                if (SUCCEEDED(psl->GetPath(buf, MAX_PATH * 2, NULL, SLGP_SHORTPATH)) && buf[0]) { *target = buf; ok = true; }
                (void)psi;
            }
        }
        ppf->Release();
    }
    psl->Release();
    return ok;
}

// ---------------- 规则表分区：走代理 / 禁止联网（有 direct 规则时再加「直连」） ----------------

// Relay matches the first rule. Only change newline conventions, never priority.
static std::wstring CanonicalizeRulesText(const std::wstring& cur) {
    std::wstring result;
    for(size_t i=!cur.empty() && cur[0]==0xFEFF ? 1:0; i<cur.size(); ++i) {
        if(cur[i]=='\r') {
            if(i+1<cur.size() && cur[i+1]=='\n') ++i;
            result+=L"\r\n";
        } else if(cur[i]=='\n') result+=L"\r\n";
        else result+=cur[i];
    }
    return result;
}
static std::wstring EditRule(const std::wstring& raw,const std::wstring& name,const std::wstring& action) {
    const std::wstring cur=CanonicalizeRulesText(raw);
    const std::wstring key=LowerW(name);
    const std::wstring rule=(name.find_first_of(L" \t#")==std::wstring::npos && name.rfind(L"@",0)!=0 ? name : L"\""+name+L"\"")+L" "+action;
    std::wstring out;
    bool done=false;
    for(size_t i=0;i<cur.size();) {
        size_t e=cur.find(L"\r\n",i);
        size_t after=e==cur.npos?cur.size():e+2;
        std::wstring line=cur.substr(i,e==cur.npos?cur.npos:e-i), token;
        size_t a=line.find_first_not_of(L" \t");
        if(a!=line.npos && line[a]!=L'#' && line[a]!=L'@') {
            if(line[a]==L'"') {
                size_t q=line.find(L'"',a+1);
                if(q!=line.npos)token=line.substr(a+1,q-a-1);
            } else token=line.substr(a,line.find_first_of(L" \t",a)-a);
        }
        if(token.empty() || LowerW(token)!=key)out.append(cur,i,after-i);
        else if(!done && !action.empty()) {
            out+=rule;if(e!=cur.npos)out+=L"\r\n"; done=true;
        }
        i=after;
    }
    if(!done && !action.empty()) {
        if(!out.empty() && out.back()!=L'\n')out+=L"\r\n";
        out+=rule+L"\r\n";
    }
    return out;
}
static std::wstring MergeRuleIntoText(const std::wstring& cur,const std::wstring& name,const std::wstring& action) {
    return EditRule(cur,name,action);
}
static std::wstring RemoveExeFromText(const std::wstring& cur,const std::wstring& name) {
    return EditRule(cur,name,L"");
}

static std::string CurrentPolicyAction(HWND hwnd)
{
    int sel = g_policy-PROXY;
    if (sel == 1) return "block";
    if (sel == 2) return "direct";
    std::string port = Trim(WideToUtf8(GetCtlText(hwnd, IDC_EDIT_DPORT)));
    if (port.empty()) port = "1080";
    return "proxy " + port;
}

static void HandleDroppedFiles(HWND hwnd, const std::vector<std::wstring>& files)
{
    std::string action = CurrentPolicyAction(hwnd);
    std::wstring actionW = Utf8ToWide(action);
    std::wstring cur = GetCtlText(hwnd, IDC_EDIT_RULES);
    std::wstring report;
    int added = 0;
    for (const auto& f : files) {
        std::wstring lower = LowerW(f);
        std::wstring target, args, exe;
        bool isLnk = lower.size() >= 4 && lower.substr(lower.size() - 4) == L".lnk";
        bool isExe = lower.size() >= 4 && lower.substr(lower.size() - 4) == L".exe";
        if (isLnk) {
            if (!ResolveLnk(f, &target, &args)) {
                report += L"• " + BaseNameW(f) + L"  无法解析快捷方式目标，已跳过\r\n";
                continue;
            }
            std::wstring tbase = LowerW(BaseNameW(target));
            if(tbase.size()<5||tbase.substr(tbase.size()-4)!=L".exe") {
                report+=L"• "+BaseNameW(f)+L"  快捷方式未指向 EXE，已跳过\r\n";
                continue;
            }
            bool pwa = (tbase == L"msedge_proxy.exe" || tbase == L"chrome_proxy.exe" ||
                        args.find(L"--app-id=") != std::wstring::npos || args.find(L"--app-url=") != std::wstring::npos);
            if (pwa) {
                std::wstring host = (target.find(L"Edge") != std::wstring::npos) ? L"msedge.exe" : L"chrome.exe";
                std::wstring q = L"「" + BaseNameW(f) + L"」是浏览器网页应用（PWA），实际流量走共享进程 " + host +
                                 L"，无法按进程单独隔离。\r\n\r\n是否改为对整个 " + host + L" 应用策略「" + actionW + L"」？\r\n（会影响该浏览器的所有窗口；选“否”则跳过这一项）";
                if (MessageBoxW(hwnd, q.c_str(), L"NetPen", MB_YESNO | MB_ICONQUESTION) != IDYES) {
                    report += L"• " + BaseNameW(f) + L"  已跳过（浏览器网页应用）\r\n";
                    continue;
                }
                exe = host;
            } else {
                exe = BaseNameW(target);
            }
        } else if (isExe) {
            DWORD attr=GetFileAttributesW(f.c_str());
            if(attr==INVALID_FILE_ATTRIBUTES || (attr&FILE_ATTRIBUTE_DIRECTORY)){
                report+=L"• "+BaseNameW(f)+L"  无法读取可执行文件，已跳过\r\n";
                continue;
            }
            exe = BaseNameW(f);
        } else {
            DWORD attr = GetFileAttributesW(f.c_str());
            if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) {
                report += L"• " + BaseNameW(f) + L"  是文件夹，请拖它的 exe 或桌面快捷方式\r\n";
            } else {
                report += L"• " + BaseNameW(f) + L"  不是快捷方式或 exe，已跳过\r\n";
            }
            continue;
        }
        if (exe.empty()) continue;
        cur = MergeRuleIntoText(cur, exe, actionW);
        report += L"• " + BaseNameW(f) + L"  →  " + exe + L"    规则：" + exe + L" " + actionW + L"\r\n";
        ++added;
    }
    if (added == 0) {
        ShowResult(hwnd, WideToUtf8(report.empty() ? L"没有可处理的项" : report), false);
        return;
    }
    std::string msg;
    if(g_dirty){
        SetWindowTextW(GetDlgItem(hwnd,IDC_EDIT_RULES),cur.c_str());
        UpdateEditor(hwnd);
        ShowResult(hwnd,"已更新编辑中的规则。请点击「保存并应用」确认所有改动。",true);
        return;
    }
    bool ok = SaveRulesText(hwnd, cur, &msg);
    if(!ok && g_lastSaved!=cur) { ShowResult(hwnd,msg,false);return; }
    SetWindowTextW(GetDlgItem(hwnd,IDC_EDIT_RULES),cur.c_str());
    UpdateEditor(hwnd);
    std::wstring full = L"已识别并处理 " + std::to_wstring(added) + L" 项：\r\n" + report + L"\r\n" + Utf8ToWide(msg);
    ShowResult(hwnd, WideToUtf8(full), ok);
    RefreshNow(hwnd);
}

// 子控件收到 WM_DROPFILES 时转发给主窗口统一处理
static LRESULT CALLBACK DropSubProc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR)
{
    if (msg == WM_DROPFILES) {
        SendMessageW(GetAncestor(h,GA_ROOT), WM_DROPFILES, wp, (LPARAM)h);
        return 0;
    }
    return DefSubclassProc(h, msg, wp, lp);
}

static BOOL CALLBACK DropEnumChildProc(HWND c, LPARAM)
{
    DragAcceptFiles(c, TRUE);
    // 提权窗口默认收不到低完整性进程（Explorer）发来的拖放消息，需要放行
    ChangeWindowMessageFilterEx(c, WM_DROPFILES, MSGFLT_ALLOW, NULL);
    ChangeWindowMessageFilterEx(c, WM_COPYDATA, MSGFLT_ALLOW, NULL);
    ChangeWindowMessageFilterEx(c, 0x0049 /* WM_COPYGLOBALDATA */, MSGFLT_ALLOW, NULL);
    SetWindowSubclass(c, DropSubProc, 1, 0);
    return TRUE;
}

static void DoReload(HWND hwnd)
{
    std::string rel;
    if(g_preview) {ShowResult(hwnd,"预览模式不会重载真实规则。",true);return;}
    if (PipeCall("reload", &rel)) {
        std::string t = Trim(rel);
        ShowResult(hwnd, t, t.rfind("ok", 0) == 0);
    } else {
        ShowResult(hwnd, "控制管道未连接：relay 未运行", false);
    }
}

// ---------------- 实时统计列表右键菜单：把进程加入 / 移出策略 ----------------

#define IDM_STAT_PROXY   41001
#define IDM_STAT_BLOCK   41002
#define IDM_STAT_DIRECT  41003
#define IDM_STAT_REMOVE  41004
#define IDM_STAT_COPY    41005


// 把一个进程加入规则（或移除），写回规则编辑框 → 校验保存 → 热加载
static void ApplyStatRule(HWND hwnd, const std::wstring& exe, const std::wstring& actionW, bool remove)
{
    std::wstring cur = GetCtlText(hwnd, IDC_EDIT_RULES);
    if (remove) {
        auto next=CanonicalizeRulesText(RemoveExeFromText(cur, exe));
        if(next==cur) {
            ShowResult(hwnd,"未找到该进程的通用规则。完整路径的规则需在编辑器中单独修改。",false);
            return;
        }
        cur=std::move(next);
    } else {
        // 只更新同名的通用规则，保留路径特例。
        cur = MergeRuleIntoText(cur, exe, actionW);
    }
    std::string msg;
    if(g_dirty){
        SetWindowTextW(GetDlgItem(hwnd,IDC_EDIT_RULES),cur.c_str());
        UpdateEditor(hwnd);
        ShowResult(hwnd,"已更新编辑中的规则。请点击「保存并应用」确认所有改动。",true);
        return;
    }
    bool ok = SaveRulesText(hwnd, cur, &msg);
    if(!ok && g_lastSaved!=cur) { ShowResult(hwnd,msg,false);return; }
    SetWindowTextW(GetDlgItem(hwnd,IDC_EDIT_RULES),cur.c_str());
    UpdateEditor(hwnd);
    std::wstring full = remove ? (L"已从规则表移除 " + exe + L" 的规则\r\n") : (L"已为 " + exe + L" 添加规则：" + exe + L" " + actionW + L"\r\n");
    full += Utf8ToWide(msg);
    ShowResult(hwnd, WideToUtf8(full), ok);
    RefreshNow(hwnd);
}

static void CopyToClipboard(HWND hwnd, const std::wstring& s)
{
    if (!OpenClipboard(hwnd)) return;
    EmptyClipboard();
    size_t bytes = (s.size() + 1) * sizeof(wchar_t);
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (g) {
        void* p = GlobalLock(g);
        if (p) { memcpy(p, s.c_str(), bytes); GlobalUnlock(g); SetClipboardData(CF_UNICODETEXT, g); }
        else GlobalFree(g);
    }
    CloseClipboard();
}

static void ShowStatsContextMenu(HWND hwnd, int idx, POINT pt)
{
    HWND lv = GetDlgItem(hwnd, IDC_LIST_STATS);
    if (!lv) return;
    if (idx < 0) {
        // 没有拿到通知里的行号时退回用点击位置做命中测试
        POINT c = pt;
        ScreenToClient(lv, &c);
        LVHITTESTINFO ht;
        memset(&ht, 0, sizeof(ht));
        ht.pt = c;
        idx = ListView_SubItemHitTest(lv, &ht);
        if (idx < 0) return;   // 点在空白处：不弹出
    }
    wchar_t buf[260] = L"";
    ListView_GetItemText(lv, idx, 0, buf, 260);
    std::wstring exe = buf;
    if (exe.empty() || exe.rfind(L"合计", 0) == 0 || exe == L"(unknown)") return;
    // 选中该行，视觉上指明操作对象
    ListView_SetItemState(lv, (int)-1, 0, LVIS_SELECTED | LVIS_FOCUSED);
    ListView_SetItemState(lv, idx, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    ListView_EnsureVisible(lv, idx, FALSE);

    std::wstring port = Utf8ToWide(Trim(WideToUtf8(GetCtlText(hwnd, IDC_EDIT_DPORT))));
    if (port.empty()) port = L"1080";
    std::wstring actProxy = L"proxy " + port;

    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, IDM_STAT_PROXY, (L"添加到策略：走代理   " + exe + L" " + actProxy).c_str());
    AppendMenuW(m, MF_STRING, IDM_STAT_BLOCK, (L"添加到策略：禁止联网   " + exe + L" block").c_str());
    AppendMenuW(m, MF_STRING, IDM_STAT_DIRECT, (L"添加到策略：直连   " + exe + L" direct").c_str());
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, IDM_STAT_REMOVE, (L"从规则表移除   " + exe).c_str());
    AppendMenuW(m, MF_STRING, IDM_STAT_COPY, (L"复制进程名   " + exe).c_str());
    SetForegroundWindow(hwnd);
    int cmd = (int)TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_LEFTALIGN | TPM_TOPALIGN, pt.x, pt.y, 0, hwnd, NULL);
    DestroyMenu(m);
    if (cmd == IDM_STAT_PROXY) ApplyStatRule(hwnd, exe, actProxy, false);
    else if (cmd == IDM_STAT_BLOCK) ApplyStatRule(hwnd, exe, L"block", false);
    else if (cmd == IDM_STAT_DIRECT) ApplyStatRule(hwnd, exe, L"direct", false);
    else if (cmd == IDM_STAT_REMOVE) ApplyStatRule(hwnd, exe, L"", true);
    else if (cmd == IDM_STAT_COPY) CopyToClipboard(hwnd, exe);
}

// ---------------- 软件搜索：开始菜单快捷方式 + 运行中的进程 ----------------

struct AppEntry {
    std::wstring display;   // 显示名（快捷方式名 / exe 名）
    std::wstring exe;       // 规则里用的 exe 名
    std::wstring path;      // exe 完整路径（取图标用，可为空）
    std::wstring source;    // 来源说明
};
static std::vector<AppEntry> g_appIndex;         // 可搜索软件索引（缓存 60 秒）
static ULONGLONG g_appIndexAt = 0;
static std::vector<AppEntry> g_searchResults;    // 当前显示在列表里的搜索结果
static volatile LONG g_searchBusy = 0;
static volatile LONG g_searchSeq = 0;

#define IDM_SEARCH_PROXY   41101
#define IDM_SEARCH_BLOCK   41102
#define IDM_SEARCH_DIRECT  41103
#define IDM_SEARCH_COPY    41104

static void ScanStartMenuDir(const std::wstring& dir, std::vector<AppEntry>& out, int depth)
{
    if (depth > 6) return;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        std::wstring full = dir + L"\\" + fd.cFileName;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) { ScanStartMenuDir(full, out, depth + 1); continue; }
        std::wstring low = LowerW(fd.cFileName);
        if (low.size() <= 4 || low.substr(low.size() - 4) != L".lnk") continue;
        std::wstring target, args;
        if (!ResolveLnk(full, &target, &args)) continue;
        std::wstring tbase = LowerW(BaseNameW(target));
        if (tbase.size() <= 4 || tbase.substr(tbase.size() - 4) != L".exe") continue;
        if (tbase.find(L"unins") != std::wstring::npos || tbase.find(L"uninst") != std::wstring::npos) continue;
        bool pwa = (tbase == L"msedge_proxy.exe" || tbase == L"chrome_proxy.exe" ||
                    args.find(L"--app-id=") != std::wstring::npos || args.find(L"--app-url=") != std::wstring::npos);
        AppEntry e;
        std::wstring fnW = fd.cFileName;
        e.display = fnW.substr(0, fnW.size() - 4);
        if (pwa) {
            e.exe = (target.find(L"Edge") != std::wstring::npos) ? L"msedge.exe" : L"chrome.exe";
            e.source = L"开始菜单·网页应用";
        } else {
            e.exe = BaseNameW(target);
            e.path = target;
            e.source = L"开始菜单";
        }
        out.push_back(e);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

static std::vector<AppEntry> BuildAppIndex()
{
    std::vector<AppEntry> raw;
    wchar_t buf[MAX_PATH] = L"";
    if (GetEnvironmentVariableW(L"APPDATA", buf, MAX_PATH))
        ScanStartMenuDir(std::wstring(buf) + L"\\Microsoft\\Windows\\Start Menu\\Programs", raw, 0);
    if (GetEnvironmentVariableW(L"ProgramData", buf, MAX_PATH))
        ScanStartMenuDir(std::wstring(buf) + L"\\Microsoft\\Windows\\Start Menu\\Programs", raw, 0);

    std::vector<AppEntry> uniq;
    std::vector<std::wstring> seen;
    auto hasSeen = [&](const std::wstring& k) {
        for (const auto& s : seen) if (s == k) return true;
        return false;
    };
    for (auto& e : raw) {
        std::wstring k = LowerW(e.exe);
        if (hasSeen(k)) continue;
        seen.push_back(k);
        uniq.push_back(e);
    }
    // 运行中的进程里补充开始菜单没有的（例如命令行程序 codex.exe / curl.exe）
    std::map<std::wstring, std::wstring> paths = SnapshotExePaths();
    static const wchar_t* kSkipProc[] = { L"system", L"registry", L"memcompression", L"secure system", L"netpenapp.exe", L"netpenrelay.exe", L"netpentray.exe", L"netpenui.exe", L"svchost.exe", L"csrss.exe", L"smss.exe", L"wininit.exe", L"services.exe", L"lsass.exe", L"dwm.exe", L"conhost.exe" };
    for (const auto& kv : paths) {
        std::wstring exe = BaseNameW(kv.second);
        std::wstring k = LowerW(exe);
        if (k.empty() || hasSeen(k)) continue;
        bool skip = false;
        for (auto* s : kSkipProc) if (k == s) { skip = true; break; }
        if (skip) continue;
        seen.push_back(k);
        AppEntry e;
        e.display = exe;
        e.exe = exe;
        e.path = kv.second;
        e.source = L"运行中";
        uniq.push_back(e);
    }
    std::sort(uniq.begin(), uniq.end(), [](const AppEntry& a, const AppEntry& b) {
        return LowerW(a.display) < LowerW(b.display);
    });
    return uniq;
}

struct SearchPayload {
    std::vector<AppEntry>* items;
    LONG seq;
};

static void SearchWorker(HWND hwnd, std::wstring query, LONG seq)
{
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    if(g_preview) {
        g_appIndex={{L"浏览器",L"browser.exe",L"",L"示例"},{L"文档编辑器",L"editor.exe",L"",L"示例"},{L"云盘同步",L"sync.exe",L"",L"示例"}};
    } else if (g_appIndexAt == 0 || GetTickCount64() - g_appIndexAt > 60000) {
        g_appIndex = BuildAppIndex();
        g_appIndexAt = GetTickCount64();
    }
    std::wstring q = LowerW(query);
    while (!q.empty() && (q.front() == L' ' || q.front() == L'\t')) q.erase(q.begin());
    while (!q.empty() && (q.back() == L' ' || q.back() == L'\t')) q.pop_back();
    std::vector<AppEntry>* res = new std::vector<AppEntry>();
    for (const auto& e : g_appIndex) {
        if (q.empty() || LowerW(e.display).find(q) != std::wstring::npos || LowerW(e.exe).find(q) != std::wstring::npos)
            res->push_back(e);
    }
    CoUninitialize();
    SearchPayload* p = new SearchPayload();
    p->items = res;
    p->seq = seq;
    PostMessageW(hwnd, WM_APP_SEARCH, 0, (LPARAM)p);
}

static void StartSearch(HWND hwnd)
{
    LONG seq = InterlockedIncrement(&g_searchSeq);
    if (InterlockedCompareExchange(&g_searchBusy, 1, 0) != 0) return;
    std::wstring q = GetCtlText(hwnd, IDC_EDIT_SEARCH);
    SetDlgItemTextW(hwnd, IDC_LBL_SEARCH, L"软件搜索：正在查找…");
    std::thread([hwnd, q, seq]() { SearchWorker(hwnd, q, seq); }).detach();
}

static void FillSearchList(HWND hwnd, const std::vector<AppEntry>& items)
{
    HWND lv = GetDlgItem(hwnd, IDC_LIST_SEARCH);
    if (!lv) return;
    const bool drawing=(GetWindowLongPtrW(lv,GWL_STYLE)&WS_VISIBLE)!=0;
    if(drawing)SendMessageW(lv, WM_SETREDRAW, FALSE, 0);
    ListView_DeleteAllItems(lv);
    int row = 0;
    for (const auto& e : items) {
        LVITEMW it;
        memset(&it, 0, sizeof(it));
        it.mask = LVIF_TEXT | LVIF_IMAGE;
        it.iItem = row;
        it.iSubItem = 0;
        it.pszText = const_cast<wchar_t*>(e.display.c_str());
        it.iImage = ExeIconIndexByPath(e.exe, e.path);
        ListView_InsertItem(lv, &it);
        ListView_SetItemText(lv, row, 1, const_cast<wchar_t*>(e.exe.c_str()));
        ListView_SetItemText(lv, row, 2, const_cast<wchar_t*>(e.source.c_str()));
        ++row;
    }
    if(drawing)SendMessageW(lv, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(lv, NULL, TRUE);
    wchar_t lbl[96];
    swprintf_s(lbl, L"共找到 %d 个应用", row);
    SetDlgItemTextW(hwnd, IDC_LBL_SEARCH, lbl);
}

static void ApplySearchEntry(HWND hwnd, int idx, const std::wstring& actionOverride)
{
    if (idx < 0 || idx >= (int)g_searchResults.size()) return;
    const AppEntry& e = g_searchResults[idx];
    std::wstring actionW = actionOverride.empty() ? Utf8ToWide(CurrentPolicyAction(hwnd)) : actionOverride;
    ApplyStatRule(hwnd, e.exe, actionW, false);
}

static void ShowSearchContextMenu(HWND hwnd, int idx, POINT pt)
{
    if (idx < 0 || idx >= (int)g_searchResults.size()) return;
    HWND lv = GetDlgItem(hwnd, IDC_LIST_SEARCH);
    if (lv) {
        ListView_SetItemState(lv, (int)-1, 0, LVIS_SELECTED | LVIS_FOCUSED);
        ListView_SetItemState(lv, idx, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    }
    const std::wstring exe = g_searchResults[idx].exe;
    std::wstring port = Utf8ToWide(Trim(WideToUtf8(GetCtlText(hwnd, IDC_EDIT_DPORT))));
    if (port.empty()) port = L"1080";
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, IDM_SEARCH_PROXY, (L"添加到策略：走代理   " + exe + L" proxy " + port).c_str());
    AppendMenuW(m, MF_STRING, IDM_SEARCH_BLOCK, (L"添加到策略：禁止联网   " + exe + L" block").c_str());
    AppendMenuW(m, MF_STRING, IDM_SEARCH_DIRECT, (L"添加到策略：直连   " + exe + L" direct").c_str());
    AppendMenuW(m, MF_SEPARATOR, 0, NULL);
    AppendMenuW(m, MF_STRING, IDM_SEARCH_COPY, (L"复制进程名   " + exe).c_str());
    SetForegroundWindow(hwnd);
    int cmd = (int)TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_LEFTALIGN | TPM_TOPALIGN, pt.x, pt.y, 0, hwnd, NULL);
    DestroyMenu(m);
    if (cmd == IDM_SEARCH_PROXY) ApplySearchEntry(hwnd, idx, L"proxy " + port);
    else if (cmd == IDM_SEARCH_BLOCK) ApplySearchEntry(hwnd, idx, L"block");
    else if (cmd == IDM_SEARCH_DIRECT) ApplySearchEntry(hwnd, idx, L"direct");
    else if (cmd == IDM_SEARCH_COPY) CopyToClipboard(hwnd, exe);
}

// 搜索框里按回车 = 点“搜索”
static LRESULT CALLBACK SearchEditProc(HWND h, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR)
{
    if(msg==WM_GETDLGCODE && wp==VK_RETURN)return DLGC_WANTALLKEYS;
    if (msg == WM_KEYDOWN && wp == VK_RETURN) {
        HWND parent = GetParent(h);
        SendMessageW(parent, WM_COMMAND, MAKEWPARAM(IDC_BTN_SEARCH, BN_CLICKED), (LPARAM)GetDlgItem(parent, IDC_BTN_SEARCH));
        return 0;
    }
    if (msg == WM_CHAR && wp == L'\r') return 0;
    return DefSubclassProc(h, msg, wp, lp);
}

// ---------------- 开机自启动（当前用户登录项 HKCU\...\Run，不需要管理员） ----------------
static const wchar_t* kAutostartDataDirDefault = L"C:\\ProgramData\\NetPen";

static std::wstring BuildAutostartCommand(const std::wstring& exe, const std::wstring& dataDir)
{
    std::wstring cmd = L"\"" + exe + L"\" --no-prompt --minimized";
    if (dataDir != kAutostartDataDirDefault) cmd += L" --data-dir " + QuoteArg(WideToUtf8(dataDir));
    return cmd;
}

static std::wstring AutostartCommand()
{
    wchar_t mod[MAX_PATH * 2] = L"";
    DWORD n = GetModuleFileNameW(NULL, mod, MAX_PATH * 2);
    std::wstring exe = (n > 0) ? std::wstring(mod, n) : std::wstring();
    return BuildAutostartCommand(exe, g_dataDir);
}

static bool IsAutostartEnabled()
{
    wchar_t buf[1024] = L"";
    DWORD sz = sizeof(buf), type = 0;
    return RegGetValueW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", L"NetPenApp",
                        RRF_RT_REG_SZ, &type, buf, &sz) == ERROR_SUCCESS && buf[0] != 0;
}

static bool EnableAutostart(std::string* msg)
{
    HKEY k = NULL;
    LONG rc = RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, NULL, 0,
                              KEY_SET_VALUE, NULL, &k, NULL);
    if (rc != ERROR_SUCCESS) { *msg = "无法打开当前用户的启动项：错误 " + std::to_string(rc); return false; }
    std::wstring cmd = AutostartCommand();
    rc = RegSetValueExW(k, L"NetPenApp", 0, REG_SZ, (const BYTE*)cmd.c_str(), (DWORD)((cmd.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(k);
    if (rc != ERROR_SUCCESS) { *msg = "写入开机自启动项失败：错误 " + std::to_string(rc); return false; }
    *msg = "已开启开机自启动，当前用户登录后将最小化运行本程序。";
    return true;
}

static bool DisableAutostart(std::string* msg)
{
    HKEY k = NULL;
    LONG rc = RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, KEY_SET_VALUE, &k);
    if (rc == ERROR_FILE_NOT_FOUND) { *msg = "已关闭开机自启动。"; return true; }
    if (rc != ERROR_SUCCESS) { *msg = "无法打开当前用户的启动项：错误 " + std::to_string(rc); return false; }
    rc = RegDeleteValueW(k, L"NetPenApp");
    RegCloseKey(k);
    if (rc != ERROR_SUCCESS && rc != ERROR_FILE_NOT_FOUND) { *msg = "移除开机自启动项失败：错误 " + std::to_string(rc); return false; }
    *msg = "已关闭开机自启动。";
    return true;
}

// ---------------- 浏览器插件自动安装 ----------------
static const wchar_t* kExtId = L"bnnemjegabibklaplmmojmahbaaegpdj";
static const wchar_t* kExtVersion = L"1.1.3";
static const wchar_t* kAppVersion = L"1.3.4";
static const wchar_t* kBridgeHost = L"com.netpen.bridge";
static const wchar_t* kExtCrxName = L"NetPen-SiteSplit.crx";

static bool EnsureDirTreeW(const std::wstring& path)
{
    if (path.empty()) return false;
    std::wstring cur;
    for (size_t i = 0; i <= path.size(); ++i) {
        if (i == path.size() || path[i] == L'\\' || path[i] == L'/') {
            if (!cur.empty() && cur.back() != L':') {
                if (!CreateDirectoryW(cur.c_str(), NULL) && GetLastError() != ERROR_ALREADY_EXISTS)
                    return false;
            }
        }
        if (i < path.size()) cur.push_back(path[i]);
    }
    return true;
}

static bool RegSetStrW(HKEY root, const std::wstring& subkey, const wchar_t* name, const std::wstring& val)
{
    HKEY k = NULL;
    LONG rc = RegCreateKeyExW(root, subkey.c_str(), 0, NULL, 0, KEY_SET_VALUE, NULL, &k, NULL);
    if (rc != ERROR_SUCCESS) return false;
    rc = RegSetValueExW(k, name, 0, REG_SZ, (const BYTE*)val.c_str(),
                        (DWORD)((val.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(k);
    return rc == ERROR_SUCCESS;
}

static bool RegDelTreeW(HKEY root, const std::wstring& subkey)
{
    LONG rc = RegDeleteTreeW(root, subkey.c_str());
    return rc == ERROR_SUCCESS || rc == ERROR_FILE_NOT_FOUND || rc == ERROR_PATH_NOT_FOUND;
}

static bool RegDelValueW(HKEY root, const std::wstring& subkey, const wchar_t* name)
{
    HKEY k = NULL;
    LONG rc = RegOpenKeyExW(root, subkey.c_str(), 0, KEY_SET_VALUE, &k);
    if (rc == ERROR_FILE_NOT_FOUND || rc == ERROR_PATH_NOT_FOUND) return true;
    if (rc != ERROR_SUCCESS) return false;
    LONG dr = RegDeleteValueW(k, name);
    RegCloseKey(k);
    return dr == ERROR_SUCCESS || dr == ERROR_FILE_NOT_FOUND;
}

static bool RegKeyIsEmpty(HKEY root, const std::wstring& subkey, bool* empty)
{
    *empty = false;
    HKEY k = NULL;
    LONG rc = RegOpenKeyExW(root, subkey.c_str(), 0, KEY_READ, &k);
    if (rc == ERROR_FILE_NOT_FOUND || rc == ERROR_PATH_NOT_FOUND) { *empty = true; return true; }
    if (rc != ERROR_SUCCESS) return false;
    bool has = false;
    if (RegEnumValueW(k, 0, NULL, NULL, NULL, NULL, NULL, NULL) != ERROR_NO_MORE_ITEMS) has = true;
    if (!has && RegEnumKeyExW(k, 0, NULL, NULL, NULL, NULL, NULL, NULL) != ERROR_NO_MORE_ITEMS) has = true;
    RegCloseKey(k);
    *empty = !has;
    return true;
}

static void PruneEmptyRegKey(HKEY root, const std::wstring& subkey)
{
    bool empty = false;
    if (RegKeyIsEmpty(root, subkey, &empty) && empty)
        RegDeleteKeyW(root, subkey.c_str());
}

// 为自签名 CRX 写入 HKCU 的 ExtensionInstallAllowlist。
// 没有允许列表时，Edge/Chrome 会把外部安装的 CRX 标成 NOT_VERIFIED 并禁用启用开关；
// 加入允许列表后，扩展仍归入“来自其他源”，但用户可在扩展页手动打开一次开关。
static bool SetAllowlistEntry(const std::wstring& subkey, const std::wstring& parentKey, bool add)
{
    bool used[1000] = {};
    bool found = false;
    HKEY k = NULL;
    LONG rc = RegOpenKeyExW(HKEY_CURRENT_USER, subkey.c_str(), 0, KEY_READ, &k);
    if (rc == ERROR_FILE_NOT_FOUND || rc == ERROR_PATH_NOT_FOUND) {
        if (!add) return true;
    } else if (rc != ERROR_SUCCESS) {
        return false;
    } else {
        for (DWORD i = 0; i < 2048; ++i) {
            wchar_t name[128] = L"";
            DWORD nl = 128, type = 0, dl = 1024;
            alignas(wchar_t) BYTE data[1024 + sizeof(wchar_t)] = {};
            LONG r = RegEnumValueW(k, i, name, &nl, NULL, &type, data, &dl);
            if (r == ERROR_NO_MORE_ITEMS) break;
            if (r != ERROR_SUCCESS) continue;
            wchar_t* end = NULL;
            long idx = wcstol(name, &end, 10);
            if (end && *end == 0 && idx >= 1 && idx < 1000) used[idx] = true;
            if ((type == REG_SZ || type == REG_EXPAND_SZ) && dl >= sizeof(wchar_t) &&
                _wcsicmp((const wchar_t*)data, kExtId) == 0)
                found = true;
        }
        RegCloseKey(k);
        // 已经处于目标状态时不需要写权限（普通权限启动也能通过检查）。
        if (add && found) return true;
        if (!add && !found) return true;
    }

    k = NULL;
    if (add) {
        rc = RegCreateKeyExW(HKEY_CURRENT_USER, subkey.c_str(), 0, NULL, 0,
                             KEY_QUERY_VALUE | KEY_SET_VALUE | KEY_ENUMERATE_SUB_KEYS,
                             NULL, &k, NULL);
    } else {
        rc = RegOpenKeyExW(HKEY_CURRENT_USER, subkey.c_str(), 0,
                           KEY_QUERY_VALUE | KEY_SET_VALUE | KEY_ENUMERATE_SUB_KEYS, &k);
    }
    if (rc != ERROR_SUCCESS) return false;

    bool ok = true;
    if (add) {
        int num = 0;
        for (int n = 1; n < 1000; ++n) if (!used[n]) { num = n; break; }
        if (num == 0) {
            ok = false;
        } else {
            wchar_t name[32];
            _snwprintf_s(name, 32, _TRUNCATE, L"%d", num);
            DWORD bytes = (DWORD)((wcslen(kExtId) + 1) * sizeof(wchar_t));
            ok = RegSetValueExW(k, name, 0, REG_SZ, (const BYTE*)kExtId, bytes) == ERROR_SUCCESS;
        }
        RegCloseKey(k);
        return ok;
    }
    for (DWORD i = 0; i < 2048; ++i) {
        wchar_t name[128] = L"";
        DWORD nl = 128, type = 0, dl = 1024;
        wchar_t data[513] = {};
        LONG r = RegEnumValueW(k, i, name, &nl, NULL, &type, (BYTE*)data, &dl);
        if (r == ERROR_NO_MORE_ITEMS) break;
        if (r != ERROR_SUCCESS) continue;
        if ((type == REG_SZ || type == REG_EXPAND_SZ) && _wcsicmp(data, kExtId) == 0) {
            if (RegDeleteValueW(k, name) != ERROR_SUCCESS) ok = false;
            else --i;  // the next value now occupies the deleted index
        }
    }
    RegCloseKey(k);
    if (ok) {
        PruneEmptyRegKey(HKEY_CURRENT_USER, subkey);
        PruneEmptyRegKey(HKEY_CURRENT_USER, parentKey);
    }
    return ok;
}

static bool BrowserExeExists(const wchar_t* rel)
{
    const wchar_t* envs[] = { L"ProgramFiles(x86)", L"ProgramFiles", L"LOCALAPPDATA" };
    for (const wchar_t* e : envs) {
        std::wstring base = GetEnvW(e);
        if (base.empty()) continue;
        if (FileExistsW(base + L"\\" + rel)) return true;
    }
    return false;
}

static bool HasEdgeBrowser() { return BrowserExeExists(L"Microsoft\\Edge\\Application\\msedge.exe"); }
static bool HasChromeBrowser() { return BrowserExeExists(L"Google\\Chrome\\Application\\chrome.exe"); }

static bool ExtensionPreference(LSTATUS status, DWORD value)
{
    // Only a saved, explicit opt-in allows a startup registry update.
    return status == ERROR_SUCCESS && value == 1;
}

static bool IsExtensionAutoInstallEnabled()
{
    DWORD v = 0, sz = sizeof(v);
    LONG rc = RegGetValueW(HKEY_CURRENT_USER, L"Software\\NetPen", L"AutoInstallExtension",
                           RRF_RT_REG_DWORD, NULL, &v, &sz);
    return ExtensionPreference(rc, v);
}

static bool SetExtensionAutoInstallPref(bool on)
{
    HKEY k = NULL;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\NetPen", 0, NULL, 0,
                        KEY_SET_VALUE, NULL, &k, NULL) != ERROR_SUCCESS) return false;
    DWORD v = on ? 1 : 0;
    LONG result = RegSetValueExW(k, L"AutoInstallExtension", 0, REG_DWORD, (const BYTE*)&v, sizeof(v));
    RegCloseKey(k);
    return result == ERROR_SUCCESS;
}

static bool ValidProxyEndpoint(const std::string& s)
{
    if (s.empty() || s.size() > 255) return false;
    for (unsigned char c : s) if (c <= 32 || c == '"' || c == '\\' || c == '/') return false;
    size_t colon = s.rfind(':');
    if (colon == std::string::npos || colon == 0 || colon + 1 >= s.size()) return false;
    int port = 0;
    for (size_t i = colon + 1; i < s.size(); ++i) {
        if (s[i] < '0' || s[i] > '9') return false;
        port = port * 10 + (s[i] - '0');
        if (port > 65535) return false;
    }
    return port >= 1;
}

// The browser extension reads proxyString from managed storage. Keeping it in
// sync with the service upstream prevents a stale 7897-style default from
// hijacking the browser while the actual local accelerator listens elsewhere.
static void SetExtensionProxyPolicyFor(const std::wstring& policyRoot, const std::wstring& value, bool remove)
{
    std::wstring sub = policyRoot + L"\\3rdparty\\extensions\\" + kExtId + L"\\policy";
    if (remove) {
        RegDelValueW(HKEY_CURRENT_USER, sub, L"proxyString");
        PruneEmptyRegKey(HKEY_CURRENT_USER, sub);
    } else {
        RegSetStrW(HKEY_CURRENT_USER, sub, L"proxyString", value);
    }
}

static void WriteExtensionProxyPolicy(const std::string& socks, bool force)
{
    if (g_preview) return;
    if (!force && !IsExtensionAutoInstallEnabled()) return;
    std::wstring value;
    bool remove = true;
    if (ValidProxyEndpoint(socks)) {
        value = L"SOCKS5 " + Utf8ToWide(socks);
        remove = false;
    }
    if (HasEdgeBrowser()) SetExtensionProxyPolicyFor(L"Software\\Policies\\Microsoft\\Edge", value, remove);
    if (HasChromeBrowser()) SetExtensionProxyPolicyFor(L"Software\\Policies\\Google\\Chrome", value, remove);
}

static std::string JsonEscapeStr(const std::string& s)
{
    std::string out;
    out.reserve(s.size() + 8);
    for (unsigned char c : s) {
        switch (c) {
        case '\\': out += "\\\\"; break;
        case '"': out += "\\\""; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) {
                char b[8];
                sprintf_s(b, "\\u%04x", (unsigned)c);
                out += b;
            } else out += (char)c;
        }
    }
    return out;
}

// Register a Chrome/Edge native messaging host so the extension can ask the
// local NetPen app for its current upstream/status without needing browser
// policies or a running local HTTP server.
static bool InstallNativeBridgeHost()
{
    std::wstring base = GetEnvW(L"LOCALAPPDATA");
    if (base.empty()) base = g_exeDir;
    std::wstring dir = base + L"\\NetPen\\bridge";
    if (!EnsureDirTreeW(dir)) return false;
    wchar_t mod[MAX_PATH * 2] = L"";
    DWORD n = GetModuleFileNameW(NULL, mod, MAX_PATH * 2);
    if (!n) return false;
    std::wstring manifest = dir + L"\\" + kBridgeHost + L".json";
    std::string exe8 = WideToUtf8(std::wstring(mod, n));
    std::string id8 = WideToUtf8(kExtId);
    std::string json = "{\n"
        "  \"name\": \"" + WideToUtf8(kBridgeHost) + "\",\n"
        "  \"description\": \"NetPen local status bridge\",\n"
        "  \"path\": \"" + JsonEscapeStr(exe8) + "\",\n"
        "  \"type\": \"stdio\",\n"
        "  \"allowed_origins\": [\"chrome-extension://" + id8 + "/\"]\n"
        "}\n";
    if (!WriteFileAll(manifest, json)) return false;
    bool ok = true;
    if (HasEdgeBrowser())
        ok = RegSetStrW(HKEY_CURRENT_USER, std::wstring(L"Software\\Microsoft\\Edge\\NativeMessagingHosts\\") + kBridgeHost, NULL, manifest) && ok;
    if (HasChromeBrowser())
        ok = RegSetStrW(HKEY_CURRENT_USER, std::wstring(L"Software\\Google\\Chrome\\NativeMessagingHosts\\") + kBridgeHost, NULL, manifest) && ok;
    return ok;
}

static void UninstallNativeBridgeHost()
{
    if (HasEdgeBrowser())
        RegDelTreeW(HKEY_CURRENT_USER, std::wstring(L"Software\\Microsoft\\Edge\\NativeMessagingHosts\\") + kBridgeHost);
    if (HasChromeBrowser())
        RegDelTreeW(HKEY_CURRENT_USER, std::wstring(L"Software\\Google\\Chrome\\NativeMessagingHosts\\") + kBridgeHost);
    std::wstring base = GetEnvW(L"LOCALAPPDATA");
    if (!base.empty()) {
        std::wstring dir = base + L"\\NetPen\\bridge";
        DeleteFileW((dir + L"\\" + kBridgeHost + L".json").c_str());
        RemoveDirectoryW(dir.c_str());
    }
}

static std::wstring FindExtensionCrx()
{
    const std::wstring name(kExtCrxName);
    const std::wstring cands[] = {
        g_exeDir + L"\\extension\\" + name,
        g_exeDir + L"\\..\\extension\\" + name,
        g_exeDir + L"\\..\\..\\extension\\" + name,
    };
    for (const auto& c : cands) if (FileExistsW(c)) return c;
    return std::wstring();
}

static bool InstallBrowserExtension(std::wstring* msg, bool quiet = false)
{
    std::wstring src = FindExtensionCrx();
    if (src.empty()) {
        *msg = L"未找到浏览器插件文件 extension\\NetPen-SiteSplit.crx，请确认发布包完整。";
        return false;
    }
    std::wstring base = GetEnvW(L"LOCALAPPDATA");
    if (base.empty()) base = g_exeDir;
    std::wstring dir = base + L"\\NetPen\\extension";
    if (!EnsureDirTreeW(dir)) {
        *msg = L"无法创建插件安装目录：" + dir;
        return false;
    }
    std::wstring dst = dir + L"\\" + kExtCrxName;
    if (!CopyFileW(src.c_str(), dst.c_str(), FALSE)) {
        *msg = L"复制插件文件失败：错误 " + std::to_wstring(GetLastError());
        return false;
    }
    bool edge = HasEdgeBrowser();
    bool chrome = HasChromeBrowser();
    bool okEdge = false, okChrome = false;
    if (edge) {
        std::wstring sub = std::wstring(L"Software\\Microsoft\\Edge\\Extensions\\") + kExtId;
        okEdge = RegSetStrW(HKEY_CURRENT_USER, sub, L"path", dst) &&
                 RegSetStrW(HKEY_CURRENT_USER, sub, L"version", kExtVersion);
    }
    if (chrome) {
        std::wstring sub = std::wstring(L"Software\\Google\\Chrome\\Extensions\\") + kExtId;
        okChrome = RegSetStrW(HKEY_CURRENT_USER, sub, L"path", dst) &&
                   RegSetStrW(HKEY_CURRENT_USER, sub, L"version", kExtVersion);
    }
    if (!edge && !chrome) {
        *msg = L"未检测到 Microsoft Edge 或 Google Chrome，暂未注册浏览器插件。";
        return false;
    }
    if ((edge && !okEdge) || (chrome && !okChrome)) {
        *msg = L"插件文件已复制，但写入浏览器扩展注册表失败。";
        return false;
    }
    bool allowEdge = true, allowChrome = true;
    if (edge) {
        allowEdge = SetAllowlistEntry(L"Software\\Policies\\Microsoft\\Edge\\ExtensionInstallAllowlist",
                                      L"Software\\Policies\\Microsoft\\Edge", true);
    }
    if (chrome) {
        allowChrome = SetAllowlistEntry(L"Software\\Policies\\Google\\Chrome\\ExtensionInstallAllowlist",
                                        L"Software\\Policies\\Google\\Chrome", true);
    }
    if (!allowEdge || !allowChrome) {
        *msg = L"插件文件已复制并写入扩展注册表，但写入浏览器允许列表失败。\n\n"
               L"请以管理员身份运行 NetPen，然后重新勾选“自动注册浏览器扩展”完成注册。";
        return false;
    }
    std::string socks = GetServiceSocksArg();
    WriteExtensionProxyPolicy(socks, false);
    bool bridgeOk = InstallNativeBridgeHost();
    *msg = L"已注册 NetPen 站点分流插件";
    if (edge) *msg += L"（Microsoft Edge）";
    if (edge && chrome) *msg += L"和 Google Chrome";
    else if (!edge && chrome) *msg += L"（Google Chrome）";
    *msg += L"。\n\n请彻底关闭并重启浏览器，然后打开扩展管理页（Edge 为 edge://extensions，Chrome 为 chrome://extensions）。\n"
            L"插件会先显示为关闭：点击一次开关；若浏览器弹出“需要额外的权限”确认框，点击“打开”即可启用，之后会一直保留。\n"
            L"Edge 可能提示“由你的组织管理”，这是本软件写入的本地允许列表策略。";
    if (ValidProxyEndpoint(socks)) {
        *msg += L"\n\n已把扩展的代理服务器同步为当前上游 SOCKS5 " + Utf8ToWide(socks) +
                L"。以后安装或切换上游时会自动更新，不会使用写死的旧端口。";
    } else {
        *msg += L"\n\n尚未检测到服务上游：请先在 NetPen 中安装/启动服务；安装后会自动把上游端口同步到扩展。"
                L"也可以手动在扩展弹窗里填写本机加速器的代理地址后再启用。";
    }
    if (bridgeOk) {
        *msg += L"\n\n已注册本地桥接（com.netpen.bridge）：扩展打开时会自动连接 NetPen 并读取当前上游与服务状态。";
    } else {
        *msg += L"\n\n注意：本地桥接注册失败，扩展仍可使用上面的同步策略或手动填写端口。";
    }
    if (!quiet) MessageBoxW(NULL, msg->c_str(), L"浏览器插件自动安装", MB_OK | MB_ICONINFORMATION);
    return true;
}

static bool UninstallBrowserExtensionReg(std::wstring* msg)
{
    bool edge = HasEdgeBrowser(), chrome = HasChromeBrowser();
    bool ok = true;
    std::wstring sub;
    if (edge) {
        sub = std::wstring(L"Software\\Microsoft\\Edge\\Extensions\\") + kExtId;
        RegDelTreeW(HKEY_CURRENT_USER, sub);
        ok = SetAllowlistEntry(L"Software\\Policies\\Microsoft\\Edge\\ExtensionInstallAllowlist",
                               L"Software\\Policies\\Microsoft\\Edge", false) && ok;
    }
    if (chrome) {
        sub = std::wstring(L"Software\\Google\\Chrome\\Extensions\\") + kExtId;
        RegDelTreeW(HKEY_CURRENT_USER, sub);
        ok = SetAllowlistEntry(L"Software\\Policies\\Google\\Chrome\\ExtensionInstallAllowlist",
                               L"Software\\Policies\\Google\\Chrome", false) && ok;
    }
    WriteExtensionProxyPolicy("", true);
    UninstallNativeBridgeHost();
    if (!ok) {
        *msg = L"已移除扩展注册表项，但清理浏览器允许列表失败，请以管理员身份重试。";
        return false;
    }
    *msg = L"已关闭浏览器插件自动安装并移除允许列表。已装入浏览器的插件可在扩展管理页手动移除。";
    return true;
}

// ---------------- 上游加速器选择菜单 ----------------
#define IDM_ACCEL_AUTO 41201
#define IDM_ACCEL_BASE 41210

// 菜单里显示的端口优先来自加速器自己的配置；未安装/未配置时回退到目录默认端口。
static int AcceleratorChoicePort(const AcceleratorSpec& a)
{
    std::wstring src;
    int port = DetectAcceleratorPort(a, &src);
    return port > 0 ? port : a.defaultPort;
}

static std::wstring AcceleratorMenuLabel(const AcceleratorSpec& a, int port, bool listening)
{
    return a.name + L"    127.0.0.1:" + std::to_wstring(port) + (listening ? L"  （运行中）" : L"  （未运行）");
}

static void ShowAcceleratorMenu(HWND hwnd)
{
    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    std::wstring cur = GetCtlText(hwnd, IDC_EDIT_SOCKS);
    std::wstring head = L"当前上游：" + (cur.empty() ? L"未填写" : cur);
    AppendMenuW(menu, MF_STRING | MF_GRAYED, 0, head.c_str());
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    AppendMenuW(menu, MF_STRING, IDM_ACCEL_AUTO, L"自动检测（使用本机已运行的加速器）");
    AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
    const auto& list = Accelerators();
    for (size_t i = 0; i < list.size(); ++i) {
        int port = AcceleratorChoicePort(list[i]);
        std::wstring label = AcceleratorMenuLabel(list[i], port, IsPortListeningLocal(port));
        AppendMenuW(menu, MF_STRING, IDM_ACCEL_BASE + (UINT)i, label.c_str());
    }
    HWND btn = GetDlgItem(hwnd, IDC_BTN_ACCEL);
    RECT rc{};
    if (btn) GetWindowRect(btn, &rc);
    int cmd = (int)TrackPopupMenu(menu, TPM_RETURNCMD | TPM_RIGHTBUTTON | TPM_LEFTALIGN | TPM_TOPALIGN,
                                  rc.left, rc.bottom, 0, hwnd, NULL);
    DestroyMenu(menu);

    if (cmd == IDM_ACCEL_AUTO) {
        g_autoFilledSocks = cur;   // 用户显式选择“自动检测”，允许覆盖当前输入框的值
        InterlockedExchange(&g_manualSocks, 0);
        g_autoBackoffUntil = 0;
        if (InterlockedCompareExchange(&g_autoBusy, 1, 0) == 0) {
            g_autoNote = L"正在检测本机可用加速器…";
            InvalidateRect(hwnd, NULL, FALSE);
            std::thread([hwnd]() { AutoWorker(hwnd, "", "", ""); }).detach();
            SetTimer(hwnd, 3, 800, NULL);
        } else {
            g_autoNote = L"正在检测中，请稍候…";
            InvalidateRect(hwnd, NULL, FALSE);
        }
        return;
    }
    int idx = cmd - IDM_ACCEL_BASE;
    if (idx < 0 || idx >= (int)list.size()) return;
    const AcceleratorSpec& a = list[idx];
    int port = AcceleratorChoicePort(a);
    bool listening = IsPortListeningLocal(port);
    std::wstring endpoint = L"127.0.0.1:" + std::to_wstring(port);
    SetDlgItemTextW(hwnd, IDC_EDIT_SOCKS, endpoint.c_str());
    g_autoFilledSocks = endpoint;
    InterlockedExchange(&g_manualSocks, 1);
    g_autoNote = L"已选择 " + a.name + L"（" + endpoint +
                 (listening ? L"，运行中）" : L"，未运行，请先启动该加速器）") +
                 L"；点击「安装 / 更新服务」后生效";
    InvalidateRect(hwnd, NULL, FALSE);
    RefreshNow(hwnd);
    SetTimer(hwnd, 3, 800, NULL);
}

// ---------------- 窗口过程 ----------------

#include "GroupedLists.h"
#include "Lists.h"
static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    switch (msg) {
    case WM_CREATE: {
        HINSTANCE hi = (HINSTANCE)GetWindowLongPtrW(hwnd, GWLP_HINSTANCE);
        auto mkBtn = [&](int id, const wchar_t* text) {
            HWND h = CreateWindowExW(0, L"BUTTON", text, WS_CHILD | WS_VISIBLE | BS_OWNERDRAW | WS_TABSTOP,
                                     0, 0, 100, 30, hwnd, (HMENU)(INT_PTR)id, hi, NULL);
            SendMessageW(h, WM_SETFONT, (WPARAM)g_font, TRUE);
            SetWindowSubclass(h,HoverProc,3,0);
            return h;
        };
        auto mkStatic = [&](int id, const wchar_t* text) {
            HWND h = CreateWindowExW(0, L"STATIC", text, WS_CHILD | WS_VISIBLE | SS_LEFT,
                                     0, 0, 100, 18, hwnd, (HMENU)(INT_PTR)id, hi, NULL);
            SendMessageW(h, WM_SETFONT, (WPARAM)g_font, TRUE);
            return h;
        };
        auto mkEdit = [&](int id, const wchar_t* text, DWORD style, HFONT font) {
            HWND h = CreateWindowExW(0, L"EDIT", text, WS_CHILD | WS_VISIBLE | WS_TABSTOP | style,
                                     0, 0, 100, 26, hwnd, (HMENU)(INT_PTR)id, hi, NULL);
            SendMessageW(h, WM_SETFONT, (WPARAM)font, TRUE);
            return h;
        };

        mkBtn(MODE_RULES,L"文本编辑");
        mkBtn(ADD_PROXY,L"添加代理应用");mkBtn(ADD_BLOCK,L"添加禁止联网的应用");
        MakeGroupControls(hwnd,hi);
        mkBtn(HOME,L"工作台");mkBtn(SETTINGS,L"服务设置");mkBtn(LOGS,L"运行日志");
        mkBtn(PROXY,L"走代理");mkBtn(BLOCK,L"禁联网");mkBtn(DIRECT,L"直连");
        mkBtn(FINDAPP,L"添加应用");mkBtn(LOGCOPY,L"复制日志");
        mkBtn(IDC_BTN_START, L"启动服务");
        mkBtn(IDC_BTN_STOP, L"停止服务");
        mkBtn(IDC_BTN_UNINSTALL, L"卸载服务");
        mkBtn(IDC_BTN_RELOAD, L"重载规则");
        mkBtn(IDC_BTN_ZYM, L"启动加速器");
        mkBtn(IDC_BTN_INSTALL, L"安装 / 更新服务");
        mkBtn(IDC_BTN_ACCEL, L"选择加速器 ▼");
        mkBtn(IDC_BTN_NETFIX, L"修复网络");
        mkBtn(IDC_BTN_SAVE,g_preview?L"预览保存":L"保存并应用");
        mkBtn(REREAD,g_preview?L"还原编辑":L"重新读取");
        mkBtn(LOGPAUSE,L"暂停刷新");
        mkBtn(RULE_HELP,L"格式说明");
        mkEdit(FILTER_STATS,L"",ES_AUTOHSCROLL,g_font);
        SendDlgItemMessageW(hwnd,FILTER_STATS,EM_SETCUEBANNER,TRUE,(LPARAM)L"筛选进程");
        SendDlgItemMessageW(hwnd,FILTER_STATS,EM_SETLIMITTEXT,260,0);

        mkEdit(IDC_EDIT_SOCKS, L"127.0.0.1:7890", ES_AUTOHSCROLL, g_font);
        mkEdit(IDC_EDIT_USER, L"", ES_AUTOHSCROLL, g_font);
        mkEdit(IDC_EDIT_PASS, L"", ES_AUTOHSCROLL | ES_PASSWORD, g_font);
        mkEdit(IDC_EDIT_DPORT, L"1080", ES_AUTOHSCROLL | ES_NUMBER | ES_CENTER, fSmall);
        mkEdit(IDC_EDIT_RULES, L"", WS_VSCROLL | ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN, g_mono);

        SendDlgItemMessageW(hwnd,IDC_EDIT_RULES,EM_SETLIMITTEXT,4*1024*1024,0);
        SendDlgItemMessageW(hwnd,IDC_EDIT_DPORT,EM_SETLIMITTEXT,5,0);
        auto check=[&](int id,const wchar_t* label) {
            HWND chk=CreateWindowExW(0,L"BUTTON",label,WS_CHILD|WS_TABSTOP|BS_AUTOCHECKBOX,
                0,0,190,22,hwnd,(HMENU)(INT_PTR)id,hi,NULL);
            SendMessageW(chk,WM_SETFONT,(WPARAM)g_font,TRUE);
        };
        check(AUTOSVC,L"自动安装、启动服务并检测上游");
        check(IDC_CHK_AUTOKILLPROXY,L"检测到系统代理时自动关闭它");
        check(IDC_CHK_AUTOSTART,L"开机自启动（登录后最小化运行）");
        if(!g_preview && IsAutostartEnabled())CheckDlgButton(hwnd,IDC_CHK_AUTOSTART,BST_CHECKED);
        check(IDC_CHK_AUTOEXT,L"自动注册浏览器扩展（Edge / Chrome）");
        if(!g_preview && IsExtensionAutoInstallEnabled())CheckDlgButton(hwnd,IDC_CHK_AUTOEXT,BST_CHECKED);
        if(g_preview || !g_admin) {
            for(int id:{(int)IDC_BTN_START,(int)IDC_BTN_STOP,(int)IDC_BTN_INSTALL,(int)IDC_BTN_UNINSTALL,(int)AUTOSVC,(int)IDC_BTN_NETFIX})
                EnableWindow(GetDlgItem(hwnd,id),FALSE);
        }
        if(g_preview)for(int id:{IDC_BTN_ZYM,IDC_BTN_ACCEL,IDC_BTN_NETFIX,IDC_CHK_AUTOKILLPROXY,IDC_BTN_RELOAD,IDC_CHK_AUTOSTART,IDC_CHK_AUTOEXT})EnableWindow(GetDlgItem(hwnd,id),FALSE);

        HWND lv = CreateWindowExW(0, WC_LISTVIEWW, L"",
                                  WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_OWNERDRAWFIXED | WS_TABSTOP | LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_NOSORTHEADER | LVS_SHAREIMAGELISTS,
                                  0, 0, 100, 100, hwnd, (HMENU)IDC_LIST_STATS, hi, NULL);
        ListView_SetExtendedListViewStyle(lv, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_LABELTIP);
        SendMessageW(lv, WM_SETFONT, (WPARAM)g_font, TRUE);
        g_statsIcons = ImageList_Create(GetSystemMetrics(SM_CXSMICON), GetSystemMetrics(SM_CYSMICON), ILC_COLOR32 | ILC_MASK, 32, 32);
        if (g_statsIcons) ListView_SetImageList(lv, g_statsIcons, LVSIL_SMALL);
        g_iconIndex.clear();
        const wchar_t* cols[9] = { L"进程", L"TCP 包", L"代理", L"拦截", L"UDP 丢弃", L"连接", L"活动", L"上行", L"下行" };
        int widths[9] = { 170, 72, 64, 64, 76, 60, 56, 76, 76 };
        for (int i = 0; i < 9; ++i) {
            LVCOLUMNW c;
            memset(&c, 0, sizeof(c));
            c.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT;
            c.fmt = (i == 0) ? LVCFMT_LEFT : LVCFMT_RIGHT;
            c.cx = widths[i];
            c.pszText = const_cast<wchar_t*>(cols[i]);
            ListView_InsertColumn(lv, i, &c);
        }

        // 软件搜索：搜索框 + 按钮 + 结果列表（与统计列表共用同一份小图标列表）
        mkStatic(IDC_LBL_SEARCH, L"搜索开始菜单和正在运行的应用");
        mkEdit(IDC_EDIT_SEARCH, L"", ES_AUTOHSCROLL, g_font);
        mkBtn(IDC_BTN_SEARCH, L"搜索");
        HWND slv = CreateWindowExW(0, WC_LISTVIEWW, L"",
                                   WS_CHILD | WS_VISIBLE | LVS_REPORT | LVS_OWNERDRAWFIXED | WS_TABSTOP | LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_NOSORTHEADER | LVS_SHAREIMAGELISTS,
                                   0, 0, 100, 100, hwnd, (HMENU)IDC_LIST_SEARCH, hi, NULL);
        ListView_SetExtendedListViewStyle(slv, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER | LVS_EX_LABELTIP);
        SendMessageW(slv, WM_SETFONT, (WPARAM)g_font, TRUE);
        if (g_statsIcons) ListView_SetImageList(slv, g_statsIcons, LVSIL_SMALL);
        {
            const wchar_t* scols[3] = { L"名称", L"程序", L"来源" };
            int swidths[3] = { 170, 120, 100 };
            for (int i = 0; i < 3; ++i) {
                LVCOLUMNW c;
                memset(&c, 0, sizeof(c));
                c.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT;
                c.fmt = LVCFMT_LEFT;
                c.cx = swidths[i];
                c.pszText = const_cast<wchar_t*>(scols[i]);
                ListView_InsertColumn(slv, i, &c);
            }
        }
        SetWindowSubclass(GetDlgItem(hwnd, IDC_EDIT_SEARCH), SearchEditProc, 2, 0);
        SendDlgItemMessageW(hwnd,IDC_EDIT_SEARCH,EM_SETCUEBANNER,TRUE,(LPARAM)L"输入应用名称或进程名");
        for(HWND list:{lv,slv}) {
            HWND hdr=ListView_GetHeader(list);
            for(int n=0;n<Header_GetItemCount(hdr);n++) {
                HDITEMW it={};it.mask=HDI_FORMAT;Header_GetItem(hdr,n,&it);it.fmt|=HDF_OWNERDRAW;Header_SetItem(hdr,n,&it);
            }
            SetWindowSubclass(list,ListProc,4,0);
        }

        HWND logEdit = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL,
                                       0, 0, 100, 100, hwnd, (HMENU)IDC_EDIT_LOG, hi, NULL);
        SendMessageW(logEdit, WM_SETFONT, (WPARAM)g_mono, TRUE);

        std::string content;
        if(g_preview) {
            g_lastSaved=L"# 优先匹配完整路径\r\n\"C:\\Work\\browser.exe\" direct\r\n\r\n"
                        L"# 代理应用\r\nbrowser.exe proxy 1080\r\nsync.exe proxy 1080\r\n\r\n"
                        L"CloudDrive.exe proxy 1080\r\n\"Voice Notes.exe\" proxy 1080\r\nMeeting.exe proxy 7890\r\n\r\n"
                        L"# 其他应用\r\nupdate.exe block\r\neditor.exe block\r\nphotos.exe block\r\n"
                        L"Archive.exe block\r\nSketch.exe block\r\n\"Video Player.exe\" block\r\n"
                        L"\r\n# 示例域名策略\r\n@default allow\r\n@domain browser.exe *.example.org deny\r\n";
        } else {
            std::string arg=GetServiceSocksArg();
            if(!arg.empty()) {g_autoFilledSocks=Utf8ToWide(arg); SetDlgItemTextW(hwnd,IDC_EDIT_SOCKS,g_autoFilledSocks.c_str());}
            if(ReadFileAll(g_rulesPath,&content)) {
                g_diskExists=true;
                g_disk=Utf8ToWide(content);
                g_readError=g_disk.find(L'\0')!=g_disk.npos || WideToUtf8(g_disk)!=content;
                g_lastSaved=CanonicalizeRulesText(g_disk);
            } else if(GetFileAttributesW(g_rulesPath.c_str())!=INVALID_FILE_ATTRIBUTES)g_readError=true;
            if(g_readError) g_autoNote=L"规则读取失败。请检查访问权限和文件编码。";
        }
        SetDlgItemTextW(hwnd,IDC_EDIT_RULES,g_lastSaved.c_str());
        UpdateEditor(hwnd);

        // 拖放：主窗口 + 所有子控件都接受拖入；提权后需放行低完整性进程发来的拖放消息
        DragAcceptFiles(hwnd, TRUE);
        ChangeWindowMessageFilterEx(hwnd, WM_DROPFILES, MSGFLT_ALLOW, NULL);
        ChangeWindowMessageFilterEx(hwnd, WM_COPYDATA, MSGFLT_ALLOW, NULL);
        ChangeWindowMessageFilterEx(hwnd, 0x0049 /* WM_COPYGLOBALDATA */, MSGFLT_ALLOW, NULL);
        EnumChildWindows(hwnd, DropEnumChildProc, 0);

        RECT rc;
        GetClientRect(hwnd, &rc);
        Layout(hwnd, rc.right - rc.left, rc.bottom - rc.top);
        if(g_preview){RefreshNow(hwnd);return 0;}
        SetTimer(hwnd, 1, 2000, NULL);
        SetTimer(hwnd, 2, 4000, NULL);
        SetTimer(hwnd, 4, 2000, NULL);   // 客户端心跳（2 秒一次）
        RefreshNow(hwnd);
        AutoTick(hwnd);
        ClientHeartbeatTick();
        return 0;
    }
    case WM_APP_AUTO: {
        AutoResult* r = (AutoResult*)lp;
        if (!r->socksDetected.empty() && g_manualSocks == 0) {
            // 只在输入框还是默认值/上次自动填入值时回填，避免覆盖用户自己输入的上游
            std::wstring want = Utf8ToWide(r->socksDetected);
            std::wstring cur = GetCtlText(hwnd, IDC_EDIT_SOCKS);
            if (cur != want && (cur == g_autoFilledSocks || cur.empty())) {
                SetDlgItemTextW(hwnd, IDC_EDIT_SOCKS, want.c_str());
                g_autoFilledSocks = want;
            }
        }
        g_autoNote = r->note;
        if (!r->ok) g_autoBackoffUntil = GetTickCount64() + 15000;   // 失败后退避 15 秒再试
        g_autoBusy = 0;
        delete r;
        RefreshNow(hwnd);
        // 立刻用新状态刷新一次状态栏（RefreshNow 是异步的，稍后再刷）
        SetTimer(hwnd, 3, 800, NULL);
        return 0;
    }
    case WM_APP_ZYM: {
        std::wstring* p = (std::wstring*)lp;
        if (p) {
            if (!p->empty()) g_autoNote = *p;
            delete p;
        }
        RefreshNow(hwnd);
        return 0;
    }
    case WM_APP_NETFIX: {
        std::wstring* p = (std::wstring*)lp;
        if (p) {
            if (!p->empty()) g_autoNote = *p;
            delete p;
        }
        RefreshNow(hwnd);
        if (!g_autoNote.empty()) MessageBoxW(hwnd, g_autoNote.c_str(), L"修复网络", MB_OK | MB_ICONINFORMATION);
        return 0;
    }
    case WM_APP_SEARCH: {
        SearchPayload* p = (SearchPayload*)lp;
        InterlockedExchange(&g_searchBusy, 0);
        if (p) {
            if (p->seq == g_searchSeq) {   // 丢弃过期结果
                g_searchResults = *p->items;
                FillSearchList(hwnd, g_searchResults);
            } else StartSearch(hwnd);
            delete p->items;
            delete p;
        }
        return 0;
    }
    case WM_DROPFILES: {
        HDROP hd = (HDROP)wp;
        UINT n = DragQueryFileW(hd, 0xFFFFFFFF, NULL, 0);
        std::vector<std::wstring> files;
        for (UINT i = 0; i < n; ++i) {
            wchar_t buf[MAX_PATH * 2] = L"";
            DragQueryFileW(hd, i, buf, MAX_PATH * 2);
            if (buf[0]) files.push_back(buf);
        }
        POINT pt{};
        if(g_grouped && g_page==HOME && DragQueryPoint(hd,&pt)) {
            HWND source=lp?(HWND)lp:hwnd;
            if(source!=hwnd && IsChild(hwnd,source))MapWindowPoints(source,hwnd,&pt,1);
            GroupGeometry geo{Frame(hwnd)};
            int j=geo.groupAt(pt);if(j>=0)SendMessageW(hwnd,WM_COMMAND,PROXY+j,0);
        }
        DragFinish(hd);
        HandleDroppedFiles(hwnd, files);
        return 0;
    }
    case WM_NOTIFY: {
        NMHDR* nh = (NMHDR*)lp;
        if (nh && nh->idFrom == IDC_LIST_STATS && nh->code == NM_RCLICK) {
            // 列表视图的 NM_RCLICK 附带 NMITEMACTIVATE：iItem 是行号，ptAction 是客户区点击点
            NMITEMACTIVATE* ia = (NMITEMACTIVATE*)lp;
            POINT pt = ia->ptAction;
            HWND lv = GetDlgItem(hwnd, IDC_LIST_STATS);
            if (lv) ClientToScreen(lv, &pt);
            ShowStatsContextMenu(hwnd, ia->iItem, pt);
        }
        if (nh && nh->idFrom == IDC_LIST_SEARCH && nh->code == NM_DBLCLK) {
            NMITEMACTIVATE* ia = (NMITEMACTIVATE*)lp;
            if (ia->iItem >= 0) ApplySearchEntry(hwnd, ia->iItem, L"");
        }
        if (nh && nh->idFrom == IDC_LIST_SEARCH && nh->code == NM_RCLICK) {
            NMITEMACTIVATE* ia = (NMITEMACTIVATE*)lp;
            POINT pt = ia->ptAction;
            HWND lv = GetDlgItem(hwnd, IDC_LIST_SEARCH);
            if (lv) ClientToScreen(lv, &pt);
            ShowSearchContextMenu(hwnd, ia->iItem, pt);
        }
        return 0;
    }
    case WM_GETMINMAXINFO: {
        MINMAXINFO *m=(MINMAXINFO*)lp;
        m->ptMinTrackSize=POINT{D(922),D(644)};return 0;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps; HDC dc=BeginPaint(hwnd,&ps);
        RECT rc;GetClientRect(hwnd,&rc);
        if(rc.right>0&&rc.bottom>0) {
            HDC mem=CreateCompatibleDC(dc);
            HBITMAP bmp=CreateCompatibleBitmap(dc,rc.right,rc.bottom);
            HGDIOBJ old=SelectObject(mem,bmp);PaintShell(hwnd,mem);
            BitBlt(dc,0,0,rc.right,rc.bottom,mem,0,0,SRCCOPY);
            SelectObject(mem,old);DeleteObject(bmp);DeleteDC(mem);
        }
        EndPaint(hwnd,&ps);return 0;
    }
    case WM_PRINTCLIENT: PaintShell(hwnd,(HDC)wp);return 0;
    case WM_ERASEBKGND: return 1;
    case WM_CTLCOLOREDIT:case WM_CTLCOLORSTATIC:case WM_CTLCOLORBTN: {
        SetTextColor((HDC)wp,GetDlgCtrlID((HWND)lp)==IDC_LBL_SEARCH?muted:ink);
        SetBkColor((HDC)wp,snow);return (LRESULT)GetStockObject(WHITE_BRUSH);
    }
    case WM_MEASUREITEM: {
        auto &d=*(MEASUREITEMSTRUCT*)lp;
        if(d.CtlType==ODT_LISTBOX) {d.itemHeight=D(30);return TRUE;}
        if(d.CtlType==ODT_LISTVIEW) {d.itemHeight=D(35);return TRUE;}
        break;
    }
    case WM_DRAWITEM: {
        auto &d=*(DRAWITEMSTRUCT*)lp;
        if(d.CtlType==ODT_LISTBOX){DrawGroupRow(d);return TRUE;}
        if(d.CtlType==ODT_BUTTON){DrawButton(d);return TRUE;}
        if(d.CtlType==ODT_LISTVIEW){DrawRow(d);return TRUE;}
        break;
    }
    case WM_SIZE:
        Layout(hwnd, LOWORD(lp), HIWORD(lp));
        return 0;
    case WM_TIMER:
        if(g_preview && wp!=1)return 0;
        if (wp == 1) RefreshNow(hwnd);
        else if (wp == 2) AutoTick(hwnd);
        else if (wp == 3) {
            KillTimer(hwnd, 3);
            // 再触发一次刷新（把服务状态/统计更新到界面）
            RefreshNow(hwnd);
        }
        else if (wp == 4) ClientHeartbeatTick();
        return 0;
    case WM_APP_REFRESH: {
        RefreshResult* r = (RefreshResult*)lp;
        ApplyRefresh(hwnd, r);
        delete r;
        InterlockedExchange(&g_refreshing, 0);
        return 0;
    }
    case WM_COMMAND: {
        int id = LOWORD(wp);
        std::string msg;
        if (HIWORD(wp)==EN_SETFOCUS || HIWORD(wp)==EN_KILLFOCUS) {InvalidateRect(hwnd,NULL,FALSE);return 0;}
        if(id==FILTER_STATS && HIWORD(wp)==EN_CHANGE) {
            g_filter=LowerW(Utf8ToWide(Trim(WideToUtf8(GetCtlText(hwnd,FILTER_STATS)))));
            FillStats(hwnd,false);InvalidateRect(hwnd,NULL,FALSE);return 0;
        }
        if(id==IDC_EDIT_RULES && HIWORD(wp)==EN_CHANGE) {UpdateEditor(hwnd);return 0;}
        if(g_preview && (id==IDC_BTN_START||id==IDC_BTN_INSTALL||id==IDC_BTN_STOP||id==IDC_BTN_UNINSTALL||
            id==IDC_BTN_ZYM||id==AUTOSVC||id==IDC_CHK_AUTOKILLPROXY||id==IDC_CHK_AUTOSTART||id==IDC_CHK_AUTOEXT))return 0;
        if (id==IDC_BTN_START||id==IDC_BTN_INSTALL||id==IDC_BTN_STOP||id==IDC_BTN_UNINSTALL) {
            if(g_automatic) {
                g_automatic=false;CheckDlgButton(hwnd,AUTOSVC,BST_UNCHECKED);
                g_autoNote.clear();
            }
            if(g_autoBusy) {ShowResult(hwnd,"自动检查正在收尾，请稍后再试。",false);return 0;}
        }
        switch(id) {
        case MODE_RULES:ShowRulesView(hwnd,!g_grouped);return 0;
        case ADD_PROXY:case ADD_BLOCK: {
            SendMessageW(hwnd,WM_COMMAND,id==ADD_PROXY?PROXY:BLOCK,0);
            if(!g_finding)SendMessageW(hwnd,WM_COMMAND,FINDAPP,0);
            SetFocus(GetDlgItem(hwnd,IDC_EDIT_SEARCH));
            SendDlgItemMessageW(hwnd,IDC_EDIT_SEARCH,EM_SETSEL,0,-1);
            return 0;
        }
        case HOME: case LOGS: case SETTINGS:
            g_page=id; Layout(hwnd,0,0);
            for(int i=HOME;i<=LOGS;++i)InvalidateRect(GetDlgItem(hwnd,i),NULL,TRUE);
            return 0;
        case PROXY: case DIRECT: case BLOCK:
            g_policy=id;
            for(int i=PROXY;i<=DIRECT;++i) InvalidateRect(GetDlgItem(hwnd,i),NULL,TRUE);
            return 0;
        case FINDAPP:
            g_finding=!g_finding;
            SetDlgItemTextW(hwnd,id,g_finding?L"返回流量":L"添加应用");
            Layout(hwnd,0,0);
            if(g_finding){SetFocus(GetDlgItem(hwnd,IDC_EDIT_SEARCH));StartSearch(hwnd);}
            return 0;
        case REREAD:ReadEditorAgain(hwnd);return 0;
        case RULE_HELP:
            MessageBoxW(hwnd,L"同一进程从上到下匹配。自身和上级进程都未命中时直连。\n\n"
                        L"browser.exe proxy 1080      通过指定端口代理\n"
                        L"update.exe block                 禁止联网\n"
                        L"editor.exe direct                   直接联网\n\n"
                        L"含空格的路径要加双引号。完整路径的例外应写在同名程序规则之前。\n"
                        L"子进程优先使用自身规则，未命中时继承最近的上级进程规则。\n\n"
                        L"可选域名策略（写在规则里，仅 proxy 规则生效）：\n"
                        L"@default deny                    未匹配域名默认拒绝（默认 allow 兼容旧版）\n"
                        L"@ask-timeout 10                  ask 等待桌面确认秒数，超时/无窗口自动拒绝\n"
                        L"@template codex codex.exe        加载常用域名白名单：codex / claude / cursor\n"
                        L"@domain codex.exe *.openai.com allow   按域名设置策略\n"
                        L"@domain 支持 allow | deny | ask | direct；显式 @domain 优先于模板；\n"
                        L"allow 走上游 SOCKS5；direct 绑定物理网卡直连以绕过 TUN；\n"
                        L"嗅不出域名（裸 IP / ECH）时按 @default 处理。\n\n"
                        L"重新读取会载入磁盘文件。重载规则会让服务重新读取磁盘文件。保存并应用会写入文件并请求服务重载。\n\n"
                        L"Ctrl + F 筛选进程     Ctrl + K 添加应用     Ctrl + S 保存规则",
                        L"分流规则格式",MB_OK|MB_ICONINFORMATION);return 0;
        case LOGPAUSE:
            g_logPaused=!g_logPaused;
            SetDlgItemTextW(hwnd,id,g_logPaused?L"继续刷新":L"暂停刷新");
            if(!g_logPaused)RefreshNow(hwnd);return 0;
        case LOGCOPY:CopyToClipboard(hwnd,GetCtlText(hwnd,IDC_EDIT_LOG));return 0;
        case AUTOSVC:
            g_automatic=IsDlgButtonChecked(hwnd,AUTOSVC)==BST_CHECKED;
            if(g_automatic) {g_manualSocks=0;g_autoBackoffUntil=0;AutoTick(hwnd);}
            else {g_autoNote.clear();InvalidateRect(hwnd,NULL,FALSE);}
            return 0;
        case IDC_CHK_AUTOSTART: {
            bool want = IsDlgButtonChecked(hwnd, IDC_CHK_AUTOSTART) == BST_CHECKED;
            std::string msg;
            bool ok = want ? EnableAutostart(&msg) : DisableAutostart(&msg);
            if (!ok) {
                CheckDlgButton(hwnd, IDC_CHK_AUTOSTART, want ? BST_UNCHECKED : BST_CHECKED);
                MessageBoxW(hwnd, Utf8ToWide(msg).c_str(), L"开机自启动", MB_OK | MB_ICONWARNING);
            } else {
                g_autoNote = Utf8ToWide(msg);
                InvalidateRect(hwnd, NULL, FALSE);
            }
            return 0;
        }
        case IDC_CHK_AUTOEXT: {
            bool want = IsDlgButtonChecked(hwnd, IDC_CHK_AUTOEXT) == BST_CHECKED;
            std::wstring msg;
            if (want && MessageBoxW(hwnd,
                L"这会在当前用户的 Edge / Chrome 中注册站点分流扩展，写入浏览器允许列表，并把当前上游端口同步给扩展。浏览器可能显示“由你的组织管理”。\n\n"
                L"下次启动 NetPen 时将自动检查注册信息。是否继续？", L"确认注册扩展",
                MB_YESNO|MB_ICONQUESTION|MB_DEFBUTTON2) != IDYES) {
                CheckDlgButton(hwnd, IDC_CHK_AUTOEXT, BST_UNCHECKED);
                return 0;
            }
            if (!SetExtensionAutoInstallPref(want)) {
                CheckDlgButton(hwnd, IDC_CHK_AUTOEXT, want ? BST_UNCHECKED : BST_CHECKED);
                ShowResult(hwnd, "扩展偏好保存失败，未更改浏览器设置。", false);
                return 0;
            }
            bool ok = want ? InstallBrowserExtension(&msg, true) : UninstallBrowserExtensionReg(&msg);
            if (!ok) {
                if (want) SetExtensionAutoInstallPref(false);
                CheckDlgButton(hwnd, IDC_CHK_AUTOEXT, BST_UNCHECKED);
                MessageBoxW(hwnd, msg.c_str(), L"浏览器插件自动安装", MB_OK | MB_ICONWARNING);
            } else {
                g_autoNote = msg;
                InvalidateRect(hwnd, NULL, FALSE);
                if (want) MessageBoxW(hwnd, msg.c_str(), L"浏览器插件自动安装", MB_OK | MB_ICONINFORMATION);
            }
            return 0;
        }
        case IDC_CHK_AUTOKILLPROXY: AutoTick(hwnd);return 0;
        case IDC_BTN_SAVE: DoSaveRules(hwnd); return 0;
        case IDC_BTN_SEARCH: StartSearch(hwnd); return 0;
        case IDC_BTN_ACCEL:
            ShowAcceleratorMenu(hwnd);
            return 0;
        case IDC_BTN_ZYM: {
            if(MessageBoxW(hwnd,L"若加速器已运行但未监听端口，程序会尝试重启它。确定继续吗？",L"启动加速器",MB_YESNO|MB_ICONQUESTION|MB_DEFBUTTON2)!=IDYES)return 0;
            // 手动「启动加速器」：后台线程里检查/启动（在跑但没监听则重启一次），完成后回主线程提示
            g_autoNote = L"正在检查 / 启动加速器…";
            RefreshNow(hwnd);
            std::thread([hwnd]() {
                std::wstring note;
                EnsureAnyAccelerator(L"", -1, &note);
                g_autoEnsureBackoffUntil = 0;
                PostMessageW(hwnd, WM_APP_ZYM, 0, (LPARAM)new std::wstring(note));
            }).detach();
            return 0;
        }
        case IDC_BTN_NETFIX: {
            // 手动「修复网络」：临时停止服务 → 重新获取 DHCP 租约 → 恢复服务 → 探测认证页
            if (InterlockedCompareExchange(&g_netFixBusy, 1, 0) != 0) return 0;
            g_autoNote = L"正在修复网络：临时停止服务并重新获取 IP，请稍候…";
            InvalidateRect(hwnd, NULL, FALSE);
            std::thread([hwnd]() {
                std::wstring note, portal;
                netfix::Run(&note, &portal);
                if (!portal.empty()) ShellExecuteW(NULL, L"open", portal.c_str(), NULL, NULL, SW_SHOWNORMAL);
                InterlockedExchange(&g_netFixBusy, 0);
                PostMessageW(hwnd, WM_APP_NETFIX, 0, (LPARAM)new std::wstring(note));
            }).detach();
            return 0;
        }
        case IDC_BTN_RELOAD: DoReload(hwnd); return 0;
        case IDC_BTN_START: {
            bool ok = StartServiceByName(&msg);
            ShowResult(hwnd, msg, ok);
            RefreshNow(hwnd);
            return 0;
        }
        case IDC_BTN_STOP: {
            bool ok = StopServiceByName(&msg);
            ShowResult(hwnd, msg, ok);
            RefreshNow(hwnd);
            return 0;
        }
        case IDC_BTN_UNINSTALL: {
            if (MessageBoxW(hwnd, L"确定卸载 NetPenRelay 服务吗？", L"NetPen", MB_OKCANCEL | MB_ICONQUESTION) != IDOK) return 0;
            bool ok = UninstallService(&msg);
            ShowResult(hwnd, msg, ok);
            RefreshNow(hwnd);
            return 0;
        }
        case IDC_BTN_INSTALL: {
            if(MessageBoxW(hwnd,L"将以当前参数安装或更新 NetPenRelay。更新会重启服务，并覆盖原有代理账号配置。确定继续吗？",
                L"服务设置",MB_YESNO|MB_ICONQUESTION|MB_DEFBUTTON2)!=IDYES)return 0;
            // 手动指定上游并安装后，不再让自动检测改写，尊重用户选择
            InterlockedExchange(&g_manualSocks, 1);
            std::string socks = Trim(WideToUtf8(GetCtlText(hwnd, IDC_EDIT_SOCKS)));
            std::string user = Trim(WideToUtf8(GetCtlText(hwnd, IDC_EDIT_USER)));
            std::string pass = WideToUtf8(GetCtlText(hwnd, IDC_EDIT_PASS));
            bool ok = InstallService(socks, user, pass, &msg);
            if(ok)SetDlgItemTextW(hwnd,IDC_EDIT_PASS,L"");
            ShowResult(hwnd, msg, ok);
            RefreshNow(hwnd);
            return 0;
        }
        }
        return 0;
    }
    case WM_CLOSE:
        if(g_dirty && MessageBoxW(hwnd,L"规则有尚未保存的改动，确定放弃并退出吗？",L"NetPen",MB_YESNO|MB_ICONWARNING|MB_DEFBUTTON2)!=IDYES) return 0;
        if(!g_preview && g_pipe && MessageBoxW(hwnd,L"关闭桌面端后，服务会阻断命中代理规则的应用。确定退出吗？",L"NetPen",MB_YESNO|MB_ICONWARNING|MB_DEFBUTTON2)!=IDYES)return 0;
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        KillTimer(hwnd, 1);
        KillTimer(hwnd, 4);
        if(!g_preview) {
            // 客户端正常关闭：立刻通知服务端视为离线（命中 proxy 规则的进程立即断网，不等 12 秒超时）
            std::string byeOut;
            PipeCall("bye", &byeOut);
        }
        if (g_statsIcons) { ImageList_Destroy(g_statsIcons); g_statsIcons = NULL; }
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// 取命令行里除程序名以外的参数部分（提权重启时原样传递，如 --data-dir ...）
static std::wstring GetArgsTail()
{
    const wchar_t* p = GetCommandLineW();
    while (*p == L' ' || *p == L'\t') ++p;
    if (*p == L'"') {
        ++p;
        while (*p && *p != L'"') ++p;
        if (*p == L'"') ++p;
    } else {
        while (*p && *p != L' ' && *p != L'\t') ++p;
    }
    while (*p == L' ' || *p == L'\t') ++p;
    return std::wstring(p);
}

// 以管理员身份（UAC 提权）重新启动自己；成功返回 true，调用方应退出当前实例
static bool RelaunchElevated()
{
    wchar_t mod[MAX_PATH] = L"";
    if (!GetModuleFileNameW(NULL, mod, MAX_PATH)) return false;
    std::wstring params = GetArgsTail();
    SHELLEXECUTEINFOW sei;
    memset(&sei, 0, sizeof(sei));
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI;
    sei.lpVerb = L"runas";
    sei.lpFile = mod;
    sei.lpParameters = params.empty() ? NULL : params.c_str();
    sei.lpDirectory = g_exeDir.c_str();
    sei.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&sei)) return false;
    if (sei.hProcess) CloseHandle(sei.hProcess);
    return true;
}

// ---------------------------------------------------------------------------
// ask 桌面确认管道（服务端）
// 协议（单行 UTF-8，制表符分隔）：
//   ASK <exe> <pid> <host> <rule> <timeoutSec>\n
// 回复：ALLOW\n / DENY\n / TIMEOUT\n；只接受同目录 NetPenRelay.exe 的连接。
// ---------------------------------------------------------------------------
static std::wstring AskWideField(const std::string& raw, size_t maxChars)
{
    std::wstring w = Utf8ToWide(raw), out;
    for (wchar_t c : w) {
        if (out.size() >= maxChars) break;
        if (c < 0x20 || c == 0x7f) c = L' ';
        out.push_back(c);
    }
    return out;
}

static bool AskClientTrusted(HANDLE pipe)
{
    DWORD pid = 0;
    if (!GetNamedPipeClientProcessId(pipe, &pid) || pid == 0) return false;
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!proc) return false;
    wchar_t path[1024] = L"";
    DWORD n = 1024;
    bool ok = QueryFullProcessImageNameW(proc, 0, path, &n) != FALSE;
    CloseHandle(proc);
    if (!ok) return false;
    std::wstring expected = g_askClientExePath.empty()
        ? g_exeDir + L"\\NetPenRelay.exe" : g_askClientExePath;
    return !expected.empty() && _wcsicmp(path, expected.c_str()) == 0;
}

static HANDLE CreateAskPipeInstance()
{
    PSID userSid = NULL;
    HANDLE tok = NULL;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) {
        DWORD sz = 0;
        GetTokenInformation(tok, TokenUser, NULL, 0, &sz);
        if (sz > 0) {
            std::vector<unsigned char> buf(sz);
            if (GetTokenInformation(tok, TokenUser, buf.data(), sz, &sz))
                userSid = ((TOKEN_USER*)buf.data())->User.Sid;
        }
        if (userSid) {
            std::wstring sddl = L"D:P(A;;GA;;;SY)(A;;GA;;;BA)";
            LPWSTR sidText = NULL;
            if (ConvertSidToStringSidW(userSid, &sidText) && sidText) {
                sddl += L"(A;;GA;;;" + std::wstring(sidText) + L")";
                LocalFree(sidText);
            }
            PSECURITY_DESCRIPTOR sd = NULL;
            HANDLE pipe = INVALID_HANDLE_VALUE;
            if (ConvertStringSecurityDescriptorToSecurityDescriptorW(
                    sddl.c_str(), SDDL_REVISION_1, &sd, NULL) && sd) {
                SECURITY_ATTRIBUTES sa{};
                sa.nLength = sizeof(sa);
                sa.lpSecurityDescriptor = sd;
                sa.bInheritHandle = FALSE;
                pipe = CreateNamedPipeW(
                    g_askPipeName.c_str(),
                    PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
                    PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
                    1, 4096, 4096, 0, &sa);
                LocalFree(sd);
            }
            CloseHandle(tok);
            return pipe;
        }
        CloseHandle(tok);
    }
    return INVALID_HANDLE_VALUE;
}

static int ShowAskDialog(const std::wstring& exe, unsigned long pid,
                         const std::wstring& host, const std::wstring& rule, int timeoutSec)
{
    if (g_askDialogHook) return g_askDialogHook(exe, pid, host, rule, timeoutSec);
    typedef int (WINAPI* MessageBoxTimeoutWFn)(HWND, LPCWSTR, LPCWSTR, UINT, WORD, DWORD);
    static MessageBoxTimeoutWFn timeoutBox = NULL;
    static bool resolved = false;
    if (!resolved) {
        resolved = true;
        HMODULE user32 = GetModuleHandleW(L"user32.dll");
        if (user32) timeoutBox = (MessageBoxTimeoutWFn)(void*)GetProcAddress(user32, "MessageBoxTimeoutW");
    }
    std::wstring text = L"程序：" + exe;
    if (pid) text += L"（PID " + std::to_wstring(pid) + L"）";
    text += L"\n目标域名：" + host;
    if (!rule.empty()) text += L"\n匹配规则：" + rule;
    text += L"\n\n是否允许本次连接？\n" + std::to_wstring(timeoutSec) +
            L" 秒内未选择将自动拒绝，关闭本窗口或忽略弹窗均视为拒绝。";
    const UINT flags = MB_YESNO | MB_ICONQUESTION | MB_DEFBUTTON2 | MB_TOPMOST | MB_SETFOREGROUND;
    if (timeoutBox)
        return timeoutBox(NULL, text.c_str(), L"NetPen 域名访问确认", flags, 0,
                          (DWORD)(std::clamp)(timeoutSec, 1, 60) * 1000u);
    return MessageBoxW(NULL, text.c_str(), L"NetPen 域名访问确认", flags);
}

static void HandleAskPipe(HANDLE pipe)
{
    if (!AskClientTrusted(pipe)) return;
    char buf[2048] = "";
    DWORD got = 0;
    if (!ReadFile(pipe, buf, sizeof(buf) - 1, &got, NULL) || got == 0) return;
    buf[got] = 0;
    buf[strcspn(buf, "\r\n")] = 0;
    std::vector<std::string> f;
    std::string cur;
    for (const char* p = buf;; ++p) {
        if (*p == '\t' || *p == 0) {
            f.push_back(cur);
            cur.clear();
            if (*p == 0) break;
        } else {
            cur.push_back(*p);
        }
    }
    if (f.size() != 6 || f[0] != "ASK") return;
    unsigned long pid = 0;
    int timeoutSec = 0;
    sscanf_s(f[2].c_str(), "%lu", &pid);
    if (sscanf_s(f[5].c_str(), "%d", &timeoutSec) != 1 || timeoutSec < 1 || timeoutSec > 60)
        return;
    std::wstring exe = AskWideField(f[1], 120);
    std::wstring host = AskWideField(f[3], 255);
    std::wstring rule = AskWideField(f[4], 300);
    if (exe.empty()) exe = L"(unknown)";
    if (host.empty()) host = L"(ip/ech)";
    int r = ShowAskDialog(exe, pid, host, rule, timeoutSec);
    const char* reply = r == IDYES ? "ALLOW\n" : (r == IDNO ? "DENY\n" : "TIMEOUT\n");
    DWORD written = 0;
    WriteFile(pipe, reply, (DWORD)strlen(reply), &written, NULL);
    FlushFileBuffers(pipe);
}

static DWORD WINAPI AskPipeThreadProc(LPVOID)
{
    while (g_askStopEvent && WaitForSingleObject(g_askStopEvent, 0) == WAIT_TIMEOUT) {
        HANDLE pipe = CreateAskPipeInstance();
        if (pipe == INVALID_HANDLE_VALUE) { Sleep(150); continue; }
        OVERLAPPED op{};
        op.hEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
        if (!op.hEvent) { CloseHandle(pipe); break; }
        BOOL connected = ConnectNamedPipe(pipe, &op);
        if (!connected) {
            DWORD e = GetLastError();
            if (e == ERROR_IO_PENDING) {
                HANDLE waits[2] = { g_askStopEvent, op.hEvent };
                DWORD w = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
                if (w == WAIT_OBJECT_0) {
                    CancelIoEx(pipe, &op);
                    DWORD dummy = 0;
                    GetOverlappedResult(pipe, &op, &dummy, TRUE);
                    CloseHandle(op.hEvent);
                    CloseHandle(pipe);
                    break;
                }
                connected = (w == WAIT_OBJECT_0 + 1);
            } else if (e == ERROR_PIPE_CONNECTED) {
                connected = TRUE;
            }
        }
        CloseHandle(op.hEvent);
        if (connected) HandleAskPipe(pipe);
        DisconnectNamedPipe(pipe);
        CloseHandle(pipe);
        if (!connected) Sleep(50);
    }
    return 0;
}

static bool StartAskPipeServer()
{
    if (g_askThread) return true;
    g_askStopEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
    if (!g_askStopEvent) return false;
    g_askThread = CreateThread(NULL, 0, AskPipeThreadProc, NULL, 0, NULL);
    if (!g_askThread) {
        CloseHandle(g_askStopEvent);
        g_askStopEvent = NULL;
        return false;
    }
    return true;
}

static void StopAskPipeServer()
{
    if (g_askStopEvent) SetEvent(g_askStopEvent);
    if (g_askThread) {
        WaitForSingleObject(g_askThread, 2000);
        CloseHandle(g_askThread);
        g_askThread = NULL;
    }
    if (g_askStopEvent) {
        CloseHandle(g_askStopEvent);
        g_askStopEvent = NULL;
    }
}

static bool ReadHandleExact(HANDLE h, void* buf, DWORD n)
{
    DWORD got = 0;
    while (got < n) {
        DWORD r = 0;
        if (!ReadFile(h, (BYTE*)buf + got, n - got, &r, NULL) || r == 0) return false;
        got += r;
    }
    return true;
}

static bool WriteHandleExact(HANDLE h, const void* buf, DWORD n)
{
    DWORD sent = 0;
    while (sent < n) {
        DWORD w = 0;
        if (!WriteFile(h, (const BYTE*)buf + sent, n - sent, &w, NULL) || w == 0) return false;
        sent += w;
    }
    return true;
}

static bool IsAllowedExtensionOrigin(const std::wstring& arg)
{
    std::wstring low = LowerW(arg);
    std::wstring withSlash = std::wstring(L"chrome-extension://") + kExtId + L"/";
    if (low.size() + 1 == withSlash.size() && withSlash.back() == L'/')
        return low == withSlash.substr(0, withSlash.size() - 1);
    return low == withSlash;
}

// Native messaging process entry: browser launches NetPenApp.exe with the
// extension origin as argv[1], then exchanges length-prefixed JSON over stdio.
static int RunNativeBridgeHost(const std::string& request)
{
    std::string reply;
    if (request.find("getStatus") == std::string::npos && request.find("ping") == std::string::npos) {
        reply = "{\"ok\":false,\"error\":\"unknown command\"}";
    } else {
        std::string state = GetServiceState();
        std::string socks = GetServiceSocksArg();
        bool listening = false;
        if (ValidProxyEndpoint(socks)) {
            size_t c = socks.rfind(':');
            int port = atoi(socks.c_str() + c + 1);
            listening = port > 0 && IsPortListeningLocal(port);
        }
        if (!ValidProxyEndpoint(socks) || !listening) {
            UpstreamInfo u = DetectUpstream();
            if (u.found && ValidProxyEndpoint(u.endpoint)) {
                socks = u.endpoint;
                listening = u.listening;
            }
        }
        std::string proxy = ValidProxyEndpoint(socks) ? ("SOCKS5 " + socks) : "";
        reply = "{\"ok\":true,\"appVersion\":\"" + WideToUtf8(kAppVersion) + "\""
                ",\"socks5\":\"" + JsonEscapeStr(socks) + "\""
                ",\"proxyString\":\"" + JsonEscapeStr(proxy) + "\""
                ",\"listening\":" + (listening ? "true" : "false") +
                ",\"serviceState\":\"" + JsonEscapeStr(state) + "\"}";
    }
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!out || out == INVALID_HANDLE_VALUE) return 1;
    DWORD len = (DWORD)reply.size();
    unsigned char hdr[4] = { (unsigned char)(len & 0xFF), (unsigned char)((len >> 8) & 0xFF),
                             (unsigned char)((len >> 16) & 0xFF), (unsigned char)((len >> 24) & 0xFF) };
    if (!WriteHandleExact(out, hdr, 4) || !WriteHandleExact(out, reply.data(), len)) return 1;
    return 0;
}

static bool TryRunNativeBridge(int* rc)
{
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    bool native = false;
    for (int i = 1; argv && i < argc; ++i) {
        if (IsAllowedExtensionOrigin(argv[i])) { native = true; break; }
    }
    if (argv) LocalFree(argv);
    if (!native) return false;
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    if (!in || in == INVALID_HANDLE_VALUE) { *rc = 1; return true; }
    unsigned char hdr[4] = {};
    if (!ReadHandleExact(in, hdr, 4)) { *rc = 1; return true; }
    DWORD n = (DWORD)hdr[0] | ((DWORD)hdr[1] << 8) | ((DWORD)hdr[2] << 16) | ((DWORD)hdr[3] << 24);
    if (n == 0 || n > 1024 * 1024) { *rc = 1; return true; }
    std::string req(n, '\0');
    if (!ReadHandleExact(in, &req[0], n)) { *rc = 1; return true; }
    *rc = RunNativeBridgeHost(req);
    return true;
}

int WINAPI wWinMain(HINSTANCE hi, HINSTANCE, LPWSTR, int show)
{
    int nativeRc = 0;
    if (TryRunNativeBridge(&nativeRc)) return nativeRc;
    SetProcessDPIAware();
    g_scale=GetDpiForSystem();
    RECT work={};SystemParametersInfoW(SPI_GETWORKAREA,0,&work,0);
    g_scale=(std::min)(g_scale,(std::min)(MulDiv(work.bottom-work.top,96,654),MulDiv(work.right-work.left,96,935)));
    g_scale=(std::max)(76,g_scale);
    Gdiplus::GdiplusStartupInput opts; ULONG_PTR gdip=0;
    if(Gdiplus::GdiplusStartup(&gdip,&opts,NULL)!=Gdiplus::Ok)return 1;
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
    int argc = 0;
    bool noPrompt = false, startMinimized = false;
    int previewDpi = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    for (int i = 1; argv && i < argc; ++i) {
        if (wcscmp(argv[i], L"--data-dir") == 0 && i + 1 < argc) g_dataDir = argv[++i];
        else if (wcscmp(argv[i],L"--preview")==0) {g_preview=true;noPrompt=true;}
        else if (wcscmp(argv[i],L"--preview-dpi")==0 && i+1 < argc) {previewDpi=_wtoi(argv[++i]); g_preview=true; noPrompt=true;}
        else if (wcscmp(argv[i], L"--no-prompt") == 0) noPrompt = true;
        else if (wcscmp(argv[i], L"--minimized") == 0) startMinimized = true;
    }
    if (argv) LocalFree(argv);
    if (g_preview && previewDpi >= 96 && previewDpi <= 192) g_scale = previewDpi;
    InitFonts();g_admin=!g_preview&&IsElevated();
    wchar_t mod[MAX_PATH] = L"";
    GetModuleFileNameW(NULL, mod, MAX_PATH);
    std::wstring exePath = mod;
    size_t slash = exePath.find_last_of(L"\\/");
    g_exeDir = (slash == std::wstring::npos) ? L"." : exePath.substr(0, slash);
    g_rulesPath = g_dataDir + L"\\rules.txt";
    g_logPath = g_dataDir + L"\\relay.log";
    g_statsPath = g_dataDir + L"\\stats.json";

    // 双击启动时若没有管理员权限：先询问是否以管理员身份重新启动（保存规则 / 启停服务需要管理员权限）
    if(!g_preview && FindWindowW(L"NetPenAppWindow",NULL)) {
        MessageBoxW(NULL,L"另一个 NetPen 桌面窗口正在运行。为避免多个窗口同时写入规则，请先关闭原窗口。也可以用 preview.cmd 独立预览新版。",
                    L"NetPen",MB_OK|MB_ICONINFORMATION);
        return 0;
    }
    if (!noPrompt && !g_admin) {
        int r = MessageBoxW(NULL,
                            L"NetPen 需要管理员权限才能保存规则表、启停 NetPenRelay 服务。\n\n是否以管理员身份运行？",
                            L"NetPen", MB_YESNO | MB_ICONQUESTION | MB_TOPMOST | MB_SETFOREGROUND);
        if (r == IDYES) {
            if (RelaunchElevated()) return 0;
            MessageBoxW(NULL, L"提权启动已取消或失败，将以普通权限继续运行（此时无法保存规则 / 启停服务）。",
                        L"NetPen", MB_OK | MB_ICONWARNING | MB_TOPMOST);
        }
    }

    INITCOMMONCONTROLSEX icc;
    icc.dwSize = sizeof(icc);
    icc.dwICC = ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES;
    InitCommonControlsEx(&icc);

    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof(wc));
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hi;
    wc.hCursor = LoadCursorW(NULL, IDC_ARROW);
    wc.hIcon=LoadIconW(hi,MAKEINTRESOURCEW(1));wc.hIconSm=(HICON)LoadImageW(hi,MAKEINTRESOURCEW(1),IMAGE_ICON,D(16),D(16),LR_SHARED);
    wc.lpszClassName = g_preview?L"NetPenPreviewWindow":L"NetPenAppWindow";
    if (!RegisterClassExW(&wc)) return 1;

    int width=(std::min)(D(1250),(int)(work.right-work.left)-6),height=(std::min)(D(858),(int)(work.bottom-work.top)-6);
    HWND hwnd = CreateWindowExW(0, wc.lpszClassName, g_preview?L"NetPen  ·  离线预览":L"NetPen  ·  网络分流控制台",
                                WS_OVERLAPPEDWINDOW|WS_CLIPCHILDREN,(work.right+work.left-width)/2,(work.bottom+work.top-height)/2,
                                width,height,NULL,NULL,hi,NULL);
    if (!hwnd) return 1;
    if (!g_preview) StartAskPipeServer();
    if (!g_preview && IsExtensionAutoInstallEnabled()) {
        std::wstring extTarget = GetEnvW(L"LOCALAPPDATA") + L"\\NetPen\\extension\\" + kExtCrxName;
        bool firstInstall = !FileExistsW(extTarget);
        std::wstring em;
        if (!InstallBrowserExtension(&em, !(firstInstall && !startMinimized)) && !em.empty())
            g_autoNote = em;
    }
    COLORREF title=snow; DwmSetWindowAttribute(hwnd,35,&title,sizeof(title));
    ShowWindow(hwnd, startMinimized ? SW_SHOWMINNOACTIVE : show);
    UpdateWindow(hwnd);

    MSG m;
    while (GetMessageW(&m, NULL, 0, 0) > 0) {
        if(m.message==WM_KEYDOWN && (GetKeyState(VK_CONTROL)&0x8000)) {
            if(m.wParam=='Z' && g_page==HOME && g_grouped &&
                (m.hwnd==GetDlgItem(hwnd,GROUP_PROXY)||m.hwnd==GetDlgItem(hwnd,GROUP_BLOCK))) {
                SendDlgItemMessageW(hwnd,IDC_EDIT_RULES,EM_UNDO,0,0);UpdateEditor(hwnd);continue;
            }
            if(m.wParam=='S' && g_page==HOME){DoSaveRules(hwnd);continue;}
            if(m.wParam=='F'||m.wParam=='K'){
                bool search=m.wParam=='K';
                SendMessageW(hwnd,WM_COMMAND,HOME,0);
                if(g_finding!=search)SendMessageW(hwnd,WM_COMMAND,FINDAPP,0);
                HWND target=GetDlgItem(hwnd,search?IDC_EDIT_SEARCH:FILTER_STATS);
                SetFocus(target);SendMessageW(target,EM_SETSEL,0,-1);continue;
            }
            if(m.wParam=='A' && (m.hwnd==GetDlgItem(hwnd,IDC_EDIT_RULES)||m.hwnd==GetDlgItem(hwnd,IDC_EDIT_LOG))) {SendMessageW(m.hwnd,EM_SETSEL,0,-1);continue;}
        }
        if(m.message==WM_KEYDOWN && m.wParam==VK_ESCAPE && m.hwnd==GetDlgItem(hwnd,FILTER_STATS)){
            SetWindowTextW(m.hwnd,L"");continue;
        }
        if (IsDialogMessageW(hwnd, &m)) continue;
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    StopAskPipeServer();
    return 0;
}
