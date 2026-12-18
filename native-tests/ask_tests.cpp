// Desktop ask-confirm pipe tests: isolated pipe, private name, no real UI.
#include "../desktop/NetPenApp.cpp"

static std::wstring g_lastExe, g_lastHost, g_lastRule;
static unsigned long g_lastPid = 0;
static int g_lastTimeout = 0;
static int g_hookCalls = 0;
static int g_hookResult = IDYES;

static int TestAskDialogHook(const std::wstring& exe, unsigned long pid,
                             const std::wstring& host, const std::wstring& rule, int timeoutSec)
{
    ++g_hookCalls;
    g_lastExe = exe; g_lastPid = pid; g_lastHost = host; g_lastRule = rule; g_lastTimeout = timeoutSec;
    return g_hookResult;
}

static HANDLE ConnectAskClient(int timeoutMs)
{
    ULONGLONG deadline = GetTickCount64() + (ULONGLONG)timeoutMs;
    for (;;) {
        HANDLE h = CreateFileW(g_askPipeName.c_str(), GENERIC_READ | GENERIC_WRITE, 0, NULL,
                               OPEN_EXISTING, 0, NULL);
        if (h != INVALID_HANDLE_VALUE) return h;
        DWORD e = GetLastError();
        if (e == ERROR_PIPE_BUSY) {
            WaitNamedPipeW(g_askPipeName.c_str(), 50);
        } else if (e == ERROR_FILE_NOT_FOUND) {
            if (GetTickCount64() >= deadline) return INVALID_HANDLE_VALUE;
            Sleep(20);
        } else {
            return INVALID_HANDLE_VALUE;
        }
    }
}

static bool AskRoundTrip(const std::string& request, std::string* reply)
{
    HANDLE h = ConnectAskClient(3000);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    BOOL ok = WriteFile(h, request.data(), (DWORD)request.size(), &written, NULL);
    if (ok) FlushFileBuffers(h);
    char buf[128] = "";
    DWORD got = 0;
    ok = ok && ReadFile(h, buf, sizeof(buf) - 1, &got, NULL) && got > 0;
    CloseHandle(h);
    if (!ok) return false;
    reply->assign(buf, got);
    return true;
}

int main()
{
    wchar_t own[1024] = L"";
    GetModuleFileNameW(NULL, own, 1024);
    g_exeDir = L"C:\\NetPenAskTest";
    g_askClientExePath = own;
    g_askPipeName = std::wstring(L"\\\\.\\pipe\\NetPen-AckTest-") + std::to_wstring(GetCurrentProcessId());
    g_askDialogHook = TestAskDialogHook;

    int count = 0, failed = 0;
    auto test = [&](bool ok, const char* name) {
        ++count; if (!ok) ++failed;
        printf("%s %s\n", ok ? "PASS" : "FAIL", name); fflush(stdout);
    };

    test(StartAskPipeServer(), "Ask confirmation server starts");
    std::string reply;

    g_hookResult = IDYES;
    g_hookCalls = 0;
    bool ok = AskRoundTrip("ASK\tbrowser.exe\t4321\texample.com\t@domain browser.exe *.example.com ask\t10\n", &reply);
    test(ok && reply == "ALLOW\n" && g_hookCalls == 1 && g_lastExe == L"browser.exe" &&
         g_lastPid == 4321 && g_lastHost == L"example.com" &&
         g_lastRule == L"@domain browser.exe *.example.com ask" && g_lastTimeout == 10,
         "Ask request is parsed and explicit YES returns ALLOW");

    g_hookResult = IDNO;
    ok = AskRoundTrip("ASK\tchat.exe\t77\tapi.example.org\t@default ask\t7\n", &reply);
    test(ok && reply == "DENY\n" && g_lastExe == L"chat.exe" && g_lastTimeout == 7,
         "Explicit NO returns DENY");

    g_hookResult = 0; // dialog timeout / dismissed
    ok = AskRoundTrip("ASK\ttool.exe\t8\thost.test\t@default ask\t3\n", &reply);
    test(ok && reply == "TIMEOUT\n", "Dialog timeout returns TIMEOUT");

    int before = g_hookCalls;
    ok = AskRoundTrip("HELLO\n", &reply);
    test(!ok && g_hookCalls == before, "Malformed request is dropped without a reply");

    ok = AskRoundTrip("ASK\tbrowser.exe\t1\texample.com\t@default ask\t0\n", &reply);
    test(!ok && g_hookCalls == before, "Out-of-range ask timeout is rejected");

    g_askClientExePath = L"C:\\Windows\\System32\\NetPenRelay.exe";
    ok = AskRoundTrip("ASK\tbrowser.exe\t1\texample.com\t@default ask\t5\n", &reply);
    test(!ok && g_hookCalls == before, "Untrusted client executable is disconnected without a reply");
    g_askClientExePath = own;

    g_hookResult = IDYES;
    ok = AskRoundTrip("ASK\t中文 程序.exe\t9\t例子.测试\t@domain * *.测试 ask\t2\n", &reply);
    test(ok && reply == "ALLOW\n" && g_lastExe == L"中文 程序.exe" && g_lastHost == L"例子.测试" &&
         g_lastRule == L"@domain * *.测试 ask" && g_lastTimeout == 2,
         "Unicode exe/host/rule survive the UTF-8 pipe protocol");

    StopAskPipeServer();
    test(StartAskPipeServer(), "Ask confirmation server restarts cleanly");
    ok = AskRoundTrip("ASK\ta.exe\t2\tb.test\t@default ask\t6\n", &reply);
    test(ok && reply == "ALLOW\n", "Restarted server serves requests");
    StopAskPipeServer();

    printf("SUMMARY: %d passed, %d failed, %d total\n", count - failed, failed, count);
    return failed ? 1 : 0;
}