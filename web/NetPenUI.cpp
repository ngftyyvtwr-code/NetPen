// NetPenUI.cpp — NetPen 本地可视化控制台
// 单文件：内置 HTTP 服务（仅监听 127.0.0.1）+ 内嵌单页界面，通过控制管道控制 NetPenRelay，
// 并可安装/启停 Windows 服务、编辑规则表（保存即热加载）、查看按进程统计与日志。
// 编译：cl /MT /utf-8 /EHsc /std:c++17 NetPenUI.cpp /link ws2_32.lib advapi32.lib shell32.lib user32.lib

#define _WINSOCK_DEPRECATED_NO_WARNINGS
#define WIN32_LEAN_AND_MEAN
#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>
#include <shellapi.h>
#include <string>
#include <vector>
#include <thread>
#include <mutex>
#include <cstdio>
#include <cstring>

#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "user32.lib")

static int g_port = 8787;
static int g_runSeconds = 0;
static bool g_noBrowser = false;
static bool g_offline = false;
static std::mutex g_ruleWrite;
static std::wstring g_dataDir = L"C:\\ProgramData\\NetPen";
static std::wstring g_rulesPath, g_logPath, g_statsPath, g_exeDir;
static const wchar_t* kPipeName = L"\\\\.\\pipe\\NetPenRelayCtl";
static const wchar_t* kSvcName = L"NetPenRelay";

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

static std::string JsonEsc(const std::string& s)
{
    std::string o;
    o.reserve(s.size() + 16);
    for (unsigned char c : s) {
        switch (c) {
        case '"': o += "\\\""; break;
        case '\\': o += "\\\\"; break;
        case '\n': o += "\\n"; break;
        case '\r': o += "\\r"; break;
        case '\t': o += "\\t"; break;
        default:
            if (c < 0x20) { char b[8]; sprintf_s(b, "\\u%04x", c); o += b; }
            else o += (char)c;
        }
    }
    return o;
}

static bool ReadFileAll(const std::wstring& path, std::string* out, DWORD* code)
{
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) { *code = GetLastError(); return false; }
    out->clear();
    char buf[8192];
    DWORD r = 0;
    BOOL ok;
    while ((ok = ReadFile(h, buf, sizeof(buf), &r, NULL)) && r > 0) out->append(buf, r);
    *code = ok ? ERROR_SUCCESS : GetLastError();
    CloseHandle(h);
    return ok != FALSE;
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

// 从文件末尾按块向前读取。最后一行有无换行符均算一行。
static bool ReadFileTail(const std::wstring& path, int maxLines, std::string* result)
{
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD err = GetLastError();
        return err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND;
    }
    LARGE_INTEGER end = {};
    bool ok = GetFileSizeEx(h, &end) != FALSE;
    const LONGLONG stop = end.QuadPart;
    char block[8192];
    std::vector<std::string> chunks;
    int lines = 0;
    while (ok && end.QuadPart > 0 && lines < maxLines) {
        DWORD count = (DWORD)((end.QuadPart > 8192) ? 8192 : end.QuadPart);
        end.QuadPart -= count;
        DWORD got = 0;
        ok = SetFilePointerEx(h, end, NULL, FILE_BEGIN) &&
             ReadFile(h, block, count, &got, NULL) && got == count;
        if (!ok) break;
        DWORD first = 0;
        for (DWORD i = count; i > 0; --i) {
            if (block[i - 1] == '\n' && end.QuadPart + i != stop && ++lines == maxLines) {
                first = i;
                break;
            }
        }
        chunks.emplace_back(block + first, count - first);
    }
    CloseHandle(h);
    if (ok) for (auto i = chunks.rbegin(); i != chunks.rend(); ++i) *result += *i;
    return ok;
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

// ---------------- 控制管道 ----------------

#include "../shared/PipeClient.h"

static bool PipeCall(const std::string& cmd, std::string* out)
{
    if (g_offline) return false;
    const DWORD timeout=cmd=="reload"?3000:cmd=="bye"?500:1500;
    return RequestRelay(kPipeName,cmd,out,timeout);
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
    if (g_offline) return "Offline";
    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if (!scm) return "Error";
    SC_HANDLE svc = OpenServiceW(scm, kSvcName, SERVICE_QUERY_STATUS);
    std::string res = !svc && GetLastError() == ERROR_SERVICE_DOES_NOT_EXIST ? "NotInstalled" : "Unknown";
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

static std::string ServiceError(DWORD code)
{
    if (code == ERROR_SERVICE_DOES_NOT_EXIST) return "服务未安装，请先安装服务";
    if (code == ERROR_ACCESS_DENIED) return "权限不足，请以管理员身份启动控制台";
    return "打开服务失败，错误码 " + std::to_string(code);
}

static bool StartServiceByName(std::string* msg)
{
    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if (!scm) { *msg = "打开服务管理器失败（需要管理员权限）"; return false; }
    SC_HANDLE svc = OpenServiceW(scm, kSvcName, SERVICE_START | SERVICE_QUERY_STATUS);
    if (!svc) { *msg = ServiceError(GetLastError()); CloseServiceHandle(scm); return false; }
    BOOL ok = StartServiceW(svc, 0, NULL);
    DWORD e = GetLastError();
    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    if (!ok && e != ERROR_SERVICE_ALREADY_RUNNING) {
        char b[128]; sprintf_s(b, "启动失败（错误码 %lu）", e); *msg = b; return false;
    }
    *msg = ok ? "正在启动服务" : "服务已在运行";
    return true;
}

static bool StopServiceByName(std::string* msg)
{
    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if (!scm) { *msg = "打开服务管理器失败（需要管理员权限）"; return false; }
    SC_HANDLE svc = OpenServiceW(scm, kSvcName, SERVICE_STOP | SERVICE_QUERY_STATUS);
    if (!svc) { *msg = ServiceError(GetLastError()); CloseServiceHandle(scm); return false; }
    SERVICE_STATUS ss;
    BOOL ok = ControlService(svc, SERVICE_CONTROL_STOP, &ss);
    DWORD e = GetLastError();
    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    if (!ok && e != ERROR_SERVICE_NOT_ACTIVE) {
        char b[128]; sprintf_s(b, "停止失败（错误码 %lu）", e); *msg = b; return false;
    }
    *msg = ok ? "正在停止服务" : "服务已停止";
    return true;
}

static bool UninstallService(std::string* msg)
{
    SC_HANDLE scm = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if (!scm) { *msg = "打开服务管理器失败（需要管理员权限）"; return false; }
    SC_HANDLE svc = OpenServiceW(scm, kSvcName, SERVICE_STOP | SERVICE_QUERY_STATUS | DELETE);
    if (!svc) { *msg = ServiceError(GetLastError()); CloseServiceHandle(scm); return false; }
    SERVICE_STATUS ss;
    ControlService(svc, SERVICE_CONTROL_STOP, &ss);
    Sleep(600);
    BOOL ok = DeleteService(svc);
    DWORD e = GetLastError();
    CloseServiceHandle(svc);
    CloseServiceHandle(scm);
    if (!ok && e != ERROR_SERVICE_MARKED_FOR_DELETE) {
        char b[128]; sprintf_s(b, "卸载失败（错误码 %lu）", e); *msg = b; return false;
    }
    *msg = "已提交卸载请求，服务停止后生效";
    return true;
}

#include "../shared/Validation.h"
#include "../shared/RuleFile.h"
#include "../shared/NetFix.h"

static bool InstallService(const std::string& socks, const std::string& user, const std::string& pass, std::string* msg)
{
    if(!CheckSocks(socks,user,pass,msg)) return false;
    DWORD attr = GetFileAttributesW((g_exeDir + L"\\NetPenRelay.exe").c_str());
    if (attr == INVALID_FILE_ATTRIBUTES || (attr & FILE_ATTRIBUTE_DIRECTORY)) {
        *msg = "找不到同目录的 NetPenRelay.exe，服务配置未更改"; return false;
    }
    CreateDirectoryW(g_dataDir.c_str(), NULL);
    if (GetFileAttributesW(g_rulesPath.c_str()) == INVALID_FILE_ATTRIBUTES) {
        std::string sample =
            "# NetPen 规则表（UTF-8，每行一条，先匹配先生效，未命中 = direct）\n"
            "# 格式：<exe名或完整路径> proxy <端口> | block | direct\n"
            "# 可选域名策略：@default allow|deny|ask|direct / @ask-timeout 秒 /\n"
            "# @template codex|claude|cursor <exe> / @domain <exe|*> <pattern> allow|deny|ask|direct\n"
            "# 先把下面的示例改成你自己的程序：\n"
            "NetPenRelay.exe direct\n"
            "# curl.exe proxy 1080\n"
            "# game.exe block\n"
            "# \"C:\\Program Files\\Google\\Chrome\\Application\\chrome.exe\" direct\n";
        if (!WriteFileAll(g_rulesPath, sample, CREATE_NEW)) { *msg = "创建初始规则失败，请检查目录权限"; return false; }
    }
    std::string disk, err;
    DWORD readError=0;
    if(!ReadFileAll(g_rulesPath,&disk,&readError)) {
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
            svc = OpenServiceW(scm, kSvcName, SERVICE_CHANGE_CONFIG | SERVICE_START | SERVICE_QUERY_STATUS);
            if (!svc) e = GetLastError();
            else {
                if (!ChangeServiceConfigW(svc, SERVICE_WIN32_OWN_PROCESS, SERVICE_AUTO_START, SERVICE_ERROR_NORMAL,
                                          bin.c_str(), NULL, NULL, NULL, NULL, NULL, L"NetPen Relay (per-process network isolation)")) {
                    e = GetLastError();
                    CloseServiceHandle(svc); CloseServiceHandle(scm);
                    char b[128]; sprintf_s(b, "更新服务配置失败（错误码 %lu）", e); *msg = b; return false;
                }
            }
        }
        if (!svc) {
            CloseServiceHandle(scm);
            char b[128]; sprintf_s(b, "创建服务失败（错误码 %lu）", e); *msg = b; return false;
        }
    }
    // 崩溃自动重启策略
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
        if (se == ERROR_SERVICE_ALREADY_RUNNING) {
            *msg = "服务配置已更新。请停止并重新启动服务以应用新配置。"; return true;
        }
        *msg = "配置已保存，但服务未启动。错误码 " + std::to_string(se);
        return false;
    }
    *msg = "配置已保存，正在启动服务";
    return true;
}

// ---------------- HTTP ----------------

static void SendAll(SOCKET s, const std::string& data)
{
    const char* p = data.data();
    size_t left = data.size();
    while (left > 0) {
        int n = send(s, p, (int)left, 0);
        if (n <= 0) break;
        p += n; left -= (size_t)n;
    }
}

static void SendResp(SOCKET s, int code, const char* ctype, const std::string& body)
{
    const char* st = code == 200 ? "OK" : (code == 400 ? "Bad Request" : (code == 404 ? "Not Found" : "Internal Server Error"));
    char hdr[512];
    int n = snprintf(hdr, sizeof(hdr),
                     "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %d\r\nConnection: close\r\nCache-Control: no-store\r\n"
                     "X-Frame-Options: DENY\r\nX-Content-Type-Options: nosniff\r\n\r\n",
                     code, st, ctype, (int)body.size());
    SendAll(s, std::string(hdr, n));
    SendAll(s, body);
}

static void SendJson(SOCKET s, int code, const std::string& json)
{
    SendResp(s, code, "application/json; charset=utf-8", json);
}

static std::string JsonStrField(const std::string& json, const std::string& key)
{
    std::string pat = "\"" + key + "\"";
    size_t p = json.find(pat);
    if (p == std::string::npos) return "";
    p = json.find(':', p + pat.size());
    if (p == std::string::npos) return "";
    p = json.find('"', p);
    if (p == std::string::npos) return "";
    std::string out;
    for (size_t i = p + 1; i < json.size(); ++i) {
        char c = json[i];
        if (c == '\\' && i + 1 < json.size()) {
            char n = json[++i];
            if (n == 'n') out += '\n';
            else if (n == 'r') out += '\r';
            else if (n == 't') out += '\t';
            else out += n;
            continue;
        }
        if (c == '"') break;
        out += c;
    }
    return out;
}

#include "ui_page.h"

static void HandleClient(SOCKET c)
{
    const DWORD timeout = 15000;
    setsockopt(c, SOL_SOCKET, SO_RCVTIMEO, (const char*)&timeout, sizeof(timeout));
    setsockopt(c, SOL_SOCKET, SO_SNDTIMEO, (const char*)&timeout, sizeof(timeout));
    std::string req;
    char buf[8192];
    size_t hdrEnd = std::string::npos;
    while (req.size() < 1024 * 1024) {
        int n = recv(c, buf, sizeof(buf), 0);
        if (n <= 0) break;
        req.append(buf, n);
        hdrEnd = req.find("\r\n\r\n");
        if (hdrEnd != std::string::npos) break;
    }
    if (hdrEnd == std::string::npos) { closesocket(c); return; }
    std::string head = req.substr(0, hdrEnd);
    std::string body = req.substr(hdrEnd + 4);

    size_t sp1 = head.find(' ');
    size_t sp2 = (sp1 == std::string::npos) ? std::string::npos : head.find(' ', sp1 + 1);
    if (sp1 == std::string::npos || sp2 == std::string::npos) { closesocket(c); return; }
    std::string method = head.substr(0, sp1);
    std::string target = head.substr(sp1 + 1, sp2 - sp1 - 1);

    // 管理界面仅接受本机同源请求。没有 Origin 的本地命令行调用仍受支持。
    auto reject = [c](const char* reason) {
        SendJson(c, 400, std::string("{\"ok\":false,\"error\":\"") + reason + "\"}");
        closesocket(c);
    };
    const std::string suffix = (g_port == 80) ? "" : ":" + std::to_string(g_port);
    std::string host, origin, expectedRevision;
    size_t cl = 0;
    bool hasLength = false;
    size_t start = head.find("\r\n");
    while (start != std::string::npos) {
        start += 2;
        size_t end = head.find("\r\n", start);
        std::string line = LowerAscii(head.substr(start, end - start));
        size_t colon = line.find(':');
        if (colon == std::string::npos) { reject("请求头格式错误"); return; }
        std::string key = line.substr(0, colon), value = Trim(line.substr(colon + 1));
        if (key == "host") host = value;
        else if (key == "origin") origin = value;
        else if (key == "x-netpen-revision") {
            if (!expectedRevision.empty() || (value != "missing" &&
                (value.size() != 64 || value.find_first_not_of("0123456789abcdef") != value.npos))) {
                reject("规则版本无效，请重新读取"); return;
            }
            expectedRevision = value;
        }
        else if (key == "transfer-encoding") { reject("不支持分块提交"); return; }
        else if (key == "content-length") {
            if (hasLength || value.empty() || value.size() > 9 || value.find_first_not_of("0123456789") != std::string::npos) {
                reject("请求长度格式错误"); return;
            }
            hasLength = true;
            cl = (size_t)strtoul(value.c_str(), NULL, 10);
        }
        start = end;
    }
    if ((host != "127.0.0.1" + suffix && host != "localhost" + suffix) || (!origin.empty() && origin != "http://" + host)) {
        reject("请从本机控制台访问"); return;
    }
    if ((method == "POST" && !hasLength) || cl > 8 * 1024 * 1024) {
        reject("请指定请求长度，提交内容最多 8 MiB"); return;
    }
    while (body.size() < cl) {
        int n = recv(c, buf, sizeof(buf), 0);
        if (n <= 0) break;
        body.append(buf, n);
    }
    if (body.size() < cl) { reject("接收不完整，未保存"); return; }
    body.resize(cl);
    if (body.find('\0') != std::string::npos) { reject("内容含有无效字符"); return; }

    std::string path = target;
    std::string query;
    size_t qm = path.find('?');
    if (qm != std::string::npos) { query = path.substr(qm + 1); path = path.substr(0, qm); }

    if (g_offline && (path.rfind("/api/service/", 0) == 0 || path == "/api/reload")) {
        SendJson(c, 200, "{\"ok\": false, \"error\": \"离线模式下不连接真实服务\"}");
    } else if (path == "/" || path == "/index.html") {
        SendResp(c, 200, "text/html; charset=utf-8", std::string(kUiHtml));
    } else if (path == "/api/status") {
        std::string stats;
        bool pipeOk = PipeCall("statsjson", &stats) && stats.find("\"processes\"")!=stats.npos && stats.find(']')!=stats.npos;
        std::string j = "{\"ok\": true, \"service\": \"" + GetServiceState() + "\", \"pipe\": " + (pipeOk ? "true" : "false") +
                        ", \"exeDir\": \"" + JsonEsc(WideToUtf8(g_exeDir)) + "\", \"dataDir\": \"" + JsonEsc(WideToUtf8(g_dataDir)) +
                        "\", \"rulesPath\": \"" + JsonEsc(WideToUtf8(g_rulesPath)) + "\", \"logPath\": \"" + JsonEsc(WideToUtf8(g_logPath)) +
                        "\", \"statsPath\": \"" + JsonEsc(WideToUtf8(g_statsPath)) + "\"}";
        SendJson(c, 200, j);
    } else if (path == "/api/stats") {
        std::string stats;
        if (PipeCall("statsjson", &stats)) {
            std::string t = Trim(stats);
            if (!t.empty() && t[0] == '{') SendResp(c, 200, "application/json; charset=utf-8", t);
            else SendJson(c, 200, "{\"ok\": false, \"error\": \"" + JsonEsc(t) + "\"}");
        } else {
            SendJson(c, 200, "{\"ok\": false, \"error\": \"控制管道未连接：relay 未运行或未启用 --ctl-pipe（服务模式默认启用）\"}");
        }
    } else if (path == "/api/rules" && method == "GET") {
        std::string content;
        DWORD code = 0;
        bool ok = ReadFileAll(g_rulesPath, &content, &code);
        if (ok && (content.find('\0')!=content.npos || (!content.empty() &&
            !MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,content.data(),(int)content.size(),NULL,0)))) {
            SendJson(c,200,"{\"ok\":false,\"error\":\"规则文件包含无效字符，请先检查 UTF-8 编码。\"}");
        } else if (!ok && code != ERROR_FILE_NOT_FOUND && code != ERROR_PATH_NOT_FOUND) {
            SendJson(c, 200, "{\"ok\":false,\"error\":\"无法读取规则文件，请检查目录权限\"}");
        } else {
            const auto revision = np_rules::Revision(ok, content);
            if (revision.empty()) SendJson(c, 200, "{\"ok\":false,\"error\":\"无法核对规则版本。\"}");
            else SendJson(c, 200, "{\"ok\": true, \"path\": \"" + JsonEsc(WideToUtf8(g_rulesPath)) + "\", \"content\": \"" +
                        JsonEsc(content) + "\", \"revision\":\"" + revision + "\", \"exists\": " + (ok ? "true" : "false") + "}");
        }
    } else if (path == "/api/rules" && method == "POST") {
        std::string err;
        if (!ValidateRules(body, &err)) {
            SendJson(c, 200, "{\"ok\": false, \"error\": \"" + JsonEsc(err) + "\"}");
        } else {
            std::lock_guard<std::mutex> lock(g_ruleWrite);
            CreateDirectoryW(g_dataDir.c_str(), NULL);
            if (!np_rules::Commit(g_rulesPath, body, expectedRevision, &err)) {
                SendJson(c, 200, "{\"ok\":false,\"error\":\"" + JsonEsc(err) + "\"}");
            } else if (g_offline) {
                SendJson(c, 200, "{\"ok\":true,\"saved\":true,\"applied\":false,\"reload\":\"已保存到离线目录\"}");
            } else {
                std::string rel;
                if (PipeCall("reload", &rel)) {
                    std::string t = Trim(rel);
                    bool ok = t.rfind("ok", 0) == 0;
                    SendJson(c, 200, std::string("{\"saved\":true,\"applied\":") + (ok ? "true" : "false") + ",\"ok\": " + (ok ? "true" : "false") + ", \"reload\": \"" + JsonEsc(t) +
                                        "\", \"error\": \"" + JsonEsc(ok ? "" : t) + "\"}");
                } else {
                    SendJson(c, 200, "{\"ok\":true,\"saved\":true,\"applied\":false,\"reload\":\"已保存，控制管道未连接，暂未确认生效\"}");
                }
            }
        }
    } else if (path == "/api/reload" && method == "POST") {
        std::string rel;
        if (PipeCall("reload", &rel)) {
            std::string t = Trim(rel);
            bool ok = t.rfind("ok", 0) == 0;
            SendJson(c, 200, std::string("{\"ok\": ") + (ok ? "true" : "false") + ", \"message\": \"" + JsonEsc(t) + "\", \"error\": \"" + JsonEsc(ok ? "" : t) + "\"}");
        } else {
            SendJson(c, 200, "{\"ok\": false, \"error\": \"控制管道未连接：relay 未运行\"}");
        }
    } else if (path == "/api/log" && method == "GET") {
        int tail = 200;
        size_t tp = query.find("tail=");
        if (tp != std::string::npos) tail = atoi(query.c_str() + tp + 5);
        if (tail < 1) tail = 1;
        if (tail > 2000) tail = 2000;
        std::string content;
        if (ReadFileTail(g_logPath, tail, &content)) SendJson(c, 200, "{\"ok\": true, \"content\": \"" + JsonEsc(content) + "\"}");
        else SendJson(c, 200, "{\"ok\":false,\"error\":\"无法读取日志文件\"}");
    } else if (path == "/api/service/start" && method == "POST") {
        std::string msg;
        bool ok = StartServiceByName(&msg);
        SendJson(c, 200, std::string("{\"ok\": ") + (ok ? "true" : "false") + ", \"message\": \"" + JsonEsc(msg) + "\", \"error\": \"" + JsonEsc(ok ? "" : msg) + "\"}");
    } else if (path == "/api/service/stop" && method == "POST") {
        std::string msg;
        bool ok = StopServiceByName(&msg);
        SendJson(c, 200, std::string("{\"ok\": ") + (ok ? "true" : "false") + ", \"message\": \"" + JsonEsc(msg) + "\", \"error\": \"" + JsonEsc(ok ? "" : msg) + "\"}");
    } else if (path == "/api/service/netfix" && method == "POST") {
        // 修复网络：临时停服务 → ipconfig /release + /renew → 恢复服务 → 探测认证页
        std::wstring note, portal;
        bool ok = netfix::Run(&note, &portal);
        const std::string text = WideToUtf8(note);
        if (!portal.empty()) ShellExecuteW(NULL, L"open", portal.c_str(), NULL, NULL, SW_SHOWNORMAL);
        std::string j = std::string("{\"ok\": ") + (ok ? "true" : "false") + ", \"message\": \"" + JsonEsc(text) + "\", \"error\": \"" + JsonEsc(ok ? "" : text) + "\"";
        if (!portal.empty()) j += ", \"portal\": \"" + JsonEsc(WideToUtf8(portal)) + "\"";
        SendJson(c, 200, j + "}");
    } else if (path == "/api/service/uninstall" && method == "POST") {
        std::string msg;
        bool ok = UninstallService(&msg);
        SendJson(c, 200, std::string("{\"ok\": ") + (ok ? "true" : "false") + ", \"message\": \"" + JsonEsc(msg) + "\", \"error\": \"" + JsonEsc(ok ? "" : msg) + "\"}");
    } else if (path == "/api/service/install" && method == "POST") {
        std::string socks = JsonStrField(body, "socks");
        std::string user = JsonStrField(body, "user");
        std::string pass = JsonStrField(body, "pass");
        std::string msg;
        bool ok = InstallService(socks, user, pass, &msg);
        SendJson(c, 200, std::string("{\"ok\": ") + (ok ? "true" : "false") + ", \"message\": \"" + JsonEsc(msg) + "\", \"error\": \"" + JsonEsc(ok ? "" : msg) + "\"}");
    } else {
        SendJson(c, 404, "{\"ok\": false, \"error\": \"not found\"}");
    }
    shutdown(c, SD_SEND);
    closesocket(c);
}

// 离线测试须显式传入已存在的临时目录，同时拒绝指向默认目录的别名。
static bool OfflineDirOk(const std::wstring& path)
{
    auto getId = [](const wchar_t* dir, BY_HANDLE_FILE_INFORMATION* id) -> DWORD {
        HANDLE h = CreateFileW(dir, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                               NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
        if (h == INVALID_HANDLE_VALUE) return GetLastError();
        DWORD err = GetFileInformationByHandle(h, id) ? ERROR_SUCCESS : GetLastError();
        CloseHandle(h);
        return err;
    };
    BY_HANDLE_FILE_INFORMATION actual = {}, original = {};
    if (getId(path.c_str(), &actual) || !(actual.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return false;
    DWORD err = getId(L"C:\\ProgramData\\NetPen", &original);
    if (err) return err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND;
    return actual.dwVolumeSerialNumber != original.dwVolumeSerialNumber ||
           actual.nFileIndexHigh != original.nFileIndexHigh || actual.nFileIndexLow != original.nFileIndexLow;
}

int wmain(int argc, wchar_t** argv)
{
    SetConsoleOutputCP(CP_UTF8);
    bool explicitDir = false;
    for (int i = 1; i < argc; ++i) {
        std::wstring a = argv[i];
        if ((a == L"--port" || a == L"--run-seconds") && i + 1 < argc) {
            const bool port = a == L"--port";
            const auto token = WideToUtf8(argv[++i]);
            unsigned value = 0;
            if (!(token == "0" && !port) && !np_rules::Number(token, port ? 5 : 7,
                    port ? 65535u : 4294967u, &value)) {
                printf("端口应为 1–65535，运行秒数应为 0–4294967。\n"); return 1;
            }
            (port ? g_port : g_runSeconds) = (int)value;
        }
        else if (a == L"--data-dir" && i + 1 < argc) { g_dataDir = argv[++i]; explicitDir = true; }
        else if (a == L"--offline") g_offline = true;
        else if (a == L"--no-browser") g_noBrowser = true;
        else if (a == L"--help" || a == L"-h") {
            printf("用法: NetPenUI.exe [--port 8787] [--data-dir C:\\ProgramData\\NetPen] [--no-browser] [--run-seconds N] [--offline]\n");
            return 0;
        } else { printf("参数未知或不完整，请使用 --help 查看用法。\n"); return 1; }
    }
    if (g_port < 1 || g_port > 65535 || g_dataDir.empty()) { printf("端口或目录无效。\n"); return 1; }
    if (g_offline && (!explicitDir || !OfflineDirOk(g_dataDir))) {
        printf("离线模式请用 --data-dir 指定已存在的独立测试目录。\n"); return 1;
    }
    wchar_t mod[MAX_PATH] = L"";
    GetModuleFileNameW(NULL, mod, MAX_PATH);
    std::wstring exePath = mod;
    size_t slash = exePath.find_last_of(L"\\/");
    g_exeDir = (slash == std::wstring::npos) ? L"." : exePath.substr(0, slash);
    g_rulesPath = g_dataDir + L"\\rules.txt";
    g_logPath = g_dataDir + L"\\relay.log";
    g_statsPath = g_dataDir + L"\\stats.json";

    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) { printf("WSAStartup failed\n"); return 1; }
    SOCKET ls = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (ls == INVALID_SOCKET) { printf("socket failed\n"); return 1; }
    sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons((u_short)g_port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(ls, (sockaddr*)&addr, sizeof(addr)) == SOCKET_ERROR) {
        printf("端口 %d 绑定失败（可能已被占用，换 --port）\n", g_port);
        return 1;
    }
    listen(ls, 32);

    char url[128];
    sprintf_s(url, "http://127.0.0.1:%d/", g_port);
    printf("NetPen 控制台已启动%s: %s\n", g_offline ? "（离线模式）" : "", url);
    printf("规则文件: %s\n", WideToUtf8(g_rulesPath).c_str());
    printf("数据目录: %s\n", WideToUtf8(g_dataDir).c_str());
    fflush(stdout);

    if (!g_noBrowser) {
        ShellExecuteW(NULL, L"open", Utf8ToWide(url).c_str(), NULL, NULL, SW_SHOWNORMAL);
    }
    if (g_runSeconds > 0) {
        std::thread([=]() { Sleep(g_runSeconds * 1000u); ExitProcess(0); }).detach();
    }
    for (;;) {
        SOCKET c = accept(ls, NULL, NULL);
        if (c == INVALID_SOCKET) break;
        std::thread([c]() { HandleClient(c); }).detach();
    }
    WSACleanup();
    return 0;
}
