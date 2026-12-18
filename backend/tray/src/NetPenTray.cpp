// NetPenTray.cpp — NetPen 托盘小程序（Win32 通知区图标）。
// 菜单：
//   查看统计  → 向 NetPenRelay 控制管道发 "stats"，弹窗显示按进程统计
//   重载规则  → 发 "reload"，立即热加载规则文件
//   退出托盘  → 仅退出托盘（不影响 NetPenRelay 服务/进程）
// 无人值守自检：NetPenTray.exe --selftest  → 向管道发 "stats"，把返回文本写到 stdout，成功退出码 0
#define WIN32_LEAN_AND_MEAN
#define UNICODE
#define _UNICODE
#include <windows.h>
#include <shellapi.h>
#include <string.h>
#include <string>

#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "user32.lib")

#define WM_TRAY_ICON (WM_APP + 1)
#define IDM_STATS   1001
#define IDM_RELOAD  1002
#define IDM_EXIT    1003

static const wchar_t* kPipeName = L"\\\\.\\pipe\\NetPenRelayCtl";
static NOTIFYICONDATAW g_nid;
static UINT g_taskbarCreated = 0;
static HINSTANCE g_inst = NULL;

// 向 relay 控制管道发一条命令（以 \n 结尾），读取全部回复（UTF-8）
static bool PipeCommand(const char* cmd, std::string* out)
{
    HANDLE h = CreateFileW(kPipeName, GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return false;
    std::string line = std::string(cmd) + "\n";
    DWORD w = 0;
    if (!WriteFile(h, line.data(), (DWORD)line.size(), &w, NULL)) { CloseHandle(h); return false; }
    FlushFileBuffers(h);
    out->clear();
    char buf[4096];
    DWORD rd = 0;
    while (ReadFile(h, buf, sizeof(buf), &rd, NULL) && rd > 0) out->append(buf, rd);
    CloseHandle(h);
    return true;
}

static std::wstring U8ToW(const std::string& s)
{
    if (s.empty()) return std::wstring();
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), NULL, 0);
    std::wstring w((size_t)n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}

static void AddTrayIcon(HWND hwnd)
{
    memset(&g_nid, 0, sizeof(g_nid));
    g_nid.cbSize = sizeof(g_nid);
    g_nid.hWnd = hwnd;
    g_nid.uID = 1;
    g_nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    g_nid.uCallbackMessage = WM_TRAY_ICON;
    g_nid.hIcon = LoadIconW(NULL, IDI_APPLICATION);
    wcscpy_s(g_nid.szTip, L"NetPen 网络隔离（右键查看统计/重载规则）");
    Shell_NotifyIconW(NIM_ADD, &g_nid);
}

static void RemoveTrayIcon()
{
    g_nid.uFlags = 0;
    Shell_NotifyIconW(NIM_DELETE, &g_nid);
}

static void ShowPipeReply(HWND hwnd, const char* cmd, const wchar_t* failText)
{
    std::string out;
    if (!PipeCommand(cmd, &out)) {
        MessageBoxW(hwnd, failText, L"NetPen", MB_OK | MB_ICONWARNING);
        return;
    }
    std::wstring w = U8ToW(out);
    MessageBoxW(hwnd, w.c_str(), L"NetPen", MB_OK | MB_ICONINFORMATION);
}

static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp)
{
    if (g_taskbarCreated && msg == g_taskbarCreated) {
        AddTrayIcon(hwnd);   // 任务栏重启后重新加图标
        return 0;
    }
    if (msg == WM_TRAY_ICON) {
        if (lp == WM_RBUTTONUP || lp == WM_CONTEXTMENU) {
            HMENU menu = CreatePopupMenu();
            AppendMenuW(menu, MF_STRING, IDM_STATS, L"查看统计");
            AppendMenuW(menu, MF_STRING, IDM_RELOAD, L"重载规则");
            AppendMenuW(menu, MF_SEPARATOR, 0, NULL);
            AppendMenuW(menu, MF_STRING, IDM_EXIT, L"退出托盘");
            POINT pt;
            GetCursorPos(&pt);
            SetForegroundWindow(hwnd);
            TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, hwnd, NULL);
            DestroyMenu(menu);
        } else if (lp == WM_LBUTTONDBLCLK) {
            ShowPipeReply(hwnd, "stats", L"无法连接 NetPenRelay（服务/进程未运行？）");
        }
        return 0;
    }
    if (msg == WM_COMMAND) {
        int id = LOWORD(wp);
        if (id == IDM_STATS) ShowPipeReply(hwnd, "stats", L"无法连接 NetPenRelay（服务/进程未运行？）");
        else if (id == IDM_RELOAD) ShowPipeReply(hwnd, "reload", L"无法连接 NetPenRelay（服务/进程未运行？）");
        else if (id == IDM_EXIT) { RemoveTrayIcon(); PostQuitMessage(0); }
        return 0;
    }
    if (msg == WM_DESTROY) { RemoveTrayIcon(); PostQuitMessage(0); return 0; }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static int SelfTest()
{
    std::string out;
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    if (!PipeCommand("stats", &out)) {
        const char* e = "selftest: pipe connect failed\n";
        if (h && h != INVALID_HANDLE_VALUE) { DWORD w = 0; WriteFile(h, e, (DWORD)strlen(e), &w, NULL); }
        return 1;
    }
    if (h && h != INVALID_HANDLE_VALUE) { DWORD w = 0; WriteFile(h, out.data(), (DWORD)out.size(), &w, NULL); }
    return 0;
}

int WINAPI WinMain(HINSTANCE inst, HINSTANCE prev, LPSTR cmdLine, int show)
{
    (void)prev; (void)show;
    g_inst = inst;
    if (cmdLine && strstr(cmdLine, "--selftest")) return SelfTest();

    WNDCLASSW wc;
    memset(&wc, 0, sizeof(wc));
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.lpszClassName = L"NetPenTrayWnd";
    RegisterClassW(&wc);
    HWND hwnd = CreateWindowExW(0, L"NetPenTrayWnd", L"NetPenTray", WS_OVERLAPPEDWINDOW,
                                CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT, CW_USEDEFAULT,
                                NULL, NULL, inst, NULL);
    if (!hwnd) return 1;
    g_taskbarCreated = RegisterWindowMessageW(L"TaskbarCreated");
    AddTrayIcon(hwnd);

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}