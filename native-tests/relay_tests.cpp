// This test uses ONLY loopback sockets, in-memory state and a dedicated worker pool.
// The real relay entry point is never invoked.
#define wmain NetPenProductionEntry
#include "../backend/relay/src/NetPenRelay.cpp"
#undef wmain
#include "../shared/PipeClient.h"
#include <filesystem>

struct End {
    SOCKET fd = INVALID_SOCKET;
    End() = default;
    End(const End&) = delete;
    ~End() { close(); }
    void close() {
        if (fd != INVALID_SOCKET) closesocket(fd);
        fd = INVALID_SOCKET;
    }
};
static bool Pair(End& peer, End& internal) {
    End listener;
    listener.fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int len = sizeof(addr);
    if (listener.fd == INVALID_SOCKET ||
        bind(listener.fd, (sockaddr*)&addr, len) ||
        listen(listener.fd, 1) ||
        getsockname(listener.fd, (sockaddr*)&addr, &len)) return false;
    peer.fd = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (peer.fd == INVALID_SOCKET || connect(peer.fd, (sockaddr*)&addr, len)) return false;
    internal.fd = accept(listener.fd, nullptr, nullptr);
    DWORD timeout = 8000;
    return internal.fd != INVALID_SOCKET &&
        !setsockopt(peer.fd, SOL_SOCKET, SO_RCVTIMEO, (char*)&timeout, sizeof(timeout)) &&
        !setsockopt(peer.fd, SOL_SOCKET, SO_SNDTIMEO, (char*)&timeout, sizeof(timeout));
}

struct Session {
    End left, right;
    HANDLE done = CreateEventW(NULL, TRUE, FALSE, NULL);
    ~Session() { if (done) CloseHandle(done); }
    bool open(const std::string& name) {
        End a, b;
        if (!done || !Pair(left, a) || !Pair(right, b)) return false;
        Redirect rd{};
        rd.exe = name;
        bool started = false;
        std::thread shortLived([&] {
            started = IocpStartSession(a.fd, b.fd, rd, "test.local", "allow",
                                        "isolated-test", NowMs(), 7, done);
        });
        shortLived.join();
        if (started) a.fd = b.fd = INVALID_SOCKET;
        return started;
    }
    bool drain() { return WaitForSingleObject(done, 8000) == WAIT_OBJECT_0; }
};

static bool Block(SOCKET source, SOCKET sink, size_t count, unsigned char seed, bool slow) {
    std::vector<unsigned char> data(count), received(count);
    for (size_t i = 0; i < count; ++i) data[i] = (unsigned char)(i * 131 + seed + (i >> 11));
    bool sent = false;
    std::thread tx([&]() { sent = SendAll(source, data.data(), data.size()); shutdown(source, SD_SEND); });
    if (slow) Sleep(100);
    char extra = 0;
    bool ok = RecvAll(sink, received.data(), count) && data == received && recv(sink, &extra, 1, 0) == 0;
    tx.join();
    return sent && ok;
}

static bool Transfer(const std::string& name, size_t n, bool duplex) {
    Session s;
    if (!s.open(name)) return false;
    bool up = false;
    std::thread sender([&] { up = Block(s.left.fd, s.right.fd, n, 17, duplex); });
    if (!duplex) sender.join(); // reverse traffic is sent AFTER a half close
    const size_t m = n / 2 + 3;
    bool down = Block(s.right.fd, s.left.fd, m, 77, false);
    if (duplex) sender.join();
    if (!up || !down || !s.drain()) return false;
    std::lock_guard<std::mutex> lk(g_mu);
    auto& stats = g_procStats[name];
    return stats.bytesUp == n + 7 && stats.bytesDown == m && stats.conns == 1 && !stats.activeConns;
}

static HANDLE MakeAskPipe(const std::wstring& name)
{
    return CreateNamedPipeW(name.c_str(), PIPE_ACCESS_DUPLEX | FILE_FLAG_FIRST_PIPE_INSTANCE,
        PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT | PIPE_REJECT_REMOTE_CLIENTS,
        1, 4096, 4096, 0, NULL);
}

static bool ServeAskOnce(HANDLE pipe, const std::string& reply, std::string* request)
{
    if (!ConnectNamedPipe(pipe, NULL) && GetLastError() != ERROR_PIPE_CONNECTED) return false;
    char buf[2048]; DWORD n = 0;
    bool got = ReadFile(pipe, buf, sizeof(buf) - 1, &n, NULL) && n > 0;
    if (got) {
        buf[n] = 0;
        request->assign(buf, n);
        DWORD w = 0;
        WriteFile(pipe, reply.data(), (DWORD)reply.size(), &w, NULL);
        FlushFileBuffers(pipe);
    }
    DisconnectNamedPipe(pipe);
    return got;
}

int main() {
    WSADATA ws{};
    if (WSAStartup(MAKEWORD(2,2), &ws)) return 2;
    int count = 0, failed = 0;
    auto test = [&](bool ok, const char* name) {
        ++count; if (!ok) ++failed;
        printf("%s %s\n", ok ? "PASS" : "FAIL", name); fflush(stdout);
    };
    {
        auto path = std::wstring(L"\\\\.\\pipe\\NetPen-CheckOnly-") + std::to_wstring(GetCurrentProcessId());
        HANDLE h = CreateLocalControlPipe(path.c_str());
        test(h != INVALID_HANDLE_VALUE, "Local-only test control pipe created");
        if (h == INVALID_HANDLE_VALUE) return 1;
        HANDLE duplicate = CreateLocalControlPipe(path.c_str());
        test(duplicate == INVALID_HANDLE_VALUE, "Control endpoint is exclusive");
        if (duplicate != INVALID_HANDLE_VALUE) CloseHandle(duplicate);
        std::atomic<int> replies(0);
        std::thread server([&] {
            for (int i=0; i<3; ++i) {
                if (!ConnectNamedPipe(h,NULL) && GetLastError()!=ERROR_PIPE_CONNECTED) break;
                HandleCtlPipe(h);
                DisconnectNamedPipe(h);
                ++replies;
            }
        });
        std::string msg;
        bool valid = true;
        for (auto cmd : {"statsjson","stats","statsjson"}) {
            std::string expected = std::string(cmd)=="stats" ? "PROCESS":"processes";
            if (!RequestRelay(path.c_str(),cmd,&msg,2000) || msg.find(expected)==msg.npos) {
                valid=false;
                CancelSynchronousIo(server.native_handle());
                break;
            }
        }
        server.join();
        CloseHandle(h);
        test(valid && replies==3,"Private control endpoint is reusable with regular desktop requests");
    }
    {
        namespace fs = std::filesystem;
        auto root = fs::absolute(L"NetPen-check-中文-" + std::to_wstring(GetCurrentProcessId()));
        if (!fs::create_directory(root)) return 1;
        const auto file = root / L"规则 🚀.txt";
        g_rulesMode = true;
        g_rulesPath = WideToUtf8(file.c_str());
        std::ofstream(file,std::ios::binary) << "app.exe block\n@default deny\n";
        test(ReloadRulesNow()==1 && g_rules.size()==1 && g_rules.front().action==NetPenActionBlock &&
             g_domainPolicy.defaultAction == DomainDeny, "Valid reload installs both candidate tables");
        auto epoch = g_decisionEpoch;
        std::ofstream(file,std::ios::binary) << "demo.exe direct\n@ask-timeout 10x\n";
        test(ReloadRulesNow()==-1 && g_rules.front().match=="app.exe" && g_domainPolicy.defaultAction==DomainDeny &&
             g_decisionEpoch==epoch, "Malformed reload leaves last known good rules active");
        std::ofstream(file,std::ios::binary) << "other.exe direct\n";
        // g_dev remains INVALID_HANDLE_VALUE. No attempt to open a driver.
        g_wfpRedirect=true;
        test(g_dev==INVALID_HANDLE_VALUE && ReloadRulesNow()==-3 && g_rules.front().match=="app.exe" &&
             g_decisionEpoch==epoch, "Unavailable driver cannot report success or discard old policy");
        g_wfpRedirect=false;
        test(ReloadRulesNow()==1 && g_rules.front().match=="other.exe" && !g_domainPolicy.enabled &&
             g_decisionEpoch!=epoch, "Replacing a valid policy invalidates earlier decisions");
        g_rulesMode=false;
        auto stats=root/L"统计.json", audit=root/L"审计.jsonl";
        g_statsFile=WideToUtf8(stats.c_str());
        g_procStats["中文.exe"].bytesUp=4294967297ULL;
        WriteProcStatsFile();
        auto read=[](const fs::path& p) {
            std::ifstream in(p,std::ios::binary);
            return std::string(std::istreambuf_iterator<char>(in),std::istreambuf_iterator<char>());
        };
        auto json=read(stats);
        test(json.find("中文.exe")!=json.npos && json.find("4294967297")!=json.npos,
             "Statistics round-trip in a Unicode folder");
        g_procStats.clear(); g_statsFile.clear();
        g_auditFile=WideToUtf8(audit.c_str()); g_auditKeep=2; g_auditMaxBytes=10;
        for (auto v: {"{\"n\":0}","{\"n\":1}","{\"n\":2}","{\"n\":3}"}) AppendAuditLine(v);
        g_auditFile.clear();
        fs::path one=audit.wstring()+L".1",two=audit.wstring()+L".2";
        test(read(audit)=="{\"n\":3}\n" && read(one)=="{\"n\":2}\n" && read(two)=="{\"n\":1}\n",
             "Unicode audit file rotates in order and retains the configured history");
        for (auto p:{file,stats,audit,one,two}) fs::remove(p);
        test(fs::remove(root),"No stray files after reload and log checks");
    }
    test(Transfer("single", 1, false), "Single byte and response after half close");
    test(Transfer("boundary", 16384, false), "Exactly one buffer, exact statistics including initial data");
    test(Transfer("tail", 16385, false), "Trailing byte after a full buffer");
    test(Transfer("duplex", 4 * 1024 * 1024 + 31, true), "4 MiB duplex, slow reader, byte-for-byte equality and EOF");
    {
        std::atomic<int> complete(0);
        std::vector<std::thread> batch;
        for (int i = 0; i < 8; ++i) batch.emplace_back([&,i] {
            for (int j = 0; j < 8; ++j) {
                if (Transfer("multi-" + std::to_string(i*8+j), 31000 + i*13+j, false)) ++complete;
            }
        });
        for (auto& t : batch) t.join();
        test(complete == 64, "64 sessions across 8 threads, accounting and independent cleanup");
    }
    {
        bool ok = true;
        for (int i=0; i<32 && ok; ++i) {
            Session s;
            if (!s.open("reset")) { ok=false; break; }
            linger reset{1,0};
            setsockopt(s.left.fd, SOL_SOCKET, SO_LINGER, (char*)&reset, sizeof(reset));
            s.left.close();
            ok = s.drain();
        }
        test(ok, "32 early resets complete without waiting for the other peer");
        std::lock_guard<std::mutex> stats(g_mu);
        test(g_procStats["reset"].activeConns == 0, "All reset sessions removed from active count");
    }
    {
        Session s;
        bool open = s.open("idle");
        IocpStopWorkers();
        test(open && s.drain() && g_sessions.empty() && g_ioWorkers.empty() && !g_iocp,
             "Shutdown cancels a pending read, drains completions and joins workers");
        Session next;
        test(!next.open("late"), "No new sessions accepted after shutdown");
    }
    {
        wchar_t own[1024] = L"";
        GetModuleFileNameW(NULL, own, 1024);
        g_askServerExePath = own;
        Redirect rd{}; rd.exe = "browser.exe"; rd.pid = 4321;
        auto pipeName = std::wstring(L"\\\\.\\pipe\\NetPen-AskRelayTest-") + std::to_wstring(GetCurrentProcessId());
        g_askPipeName = pipeName;
        HANDLE pipe = MakeAskPipe(pipeName);
        std::string request;
        std::thread server([&] { ServeAskOnce(pipe, "ALLOW\n", &request); });
        int r = PromptDesktopAsk(rd, "example.com", "@domain browser.exe *.example.com ask", 5);
        server.join(); CloseHandle(pipe);
        const std::string want = "ASK\tbrowser.exe\t4321\texample.com\t@domain browser.exe *.example.com ask\t5\n";
        test(r == 1 && request == want, "Ask pipe sends exact request and accepts explicit ALLOW");

        pipe = MakeAskPipe(pipeName);
        request.clear();
        server = std::thread([&] { ServeAskOnce(pipe, "DENY\n", &request); });
        r = PromptDesktopAsk(rd, "deny.example", "@default ask", 5);
        server.join(); CloseHandle(pipe);
        test(r == 0 && request.find("deny.example") != request.npos, "Ask pipe returns explicit DENY");

        pipe = MakeAskPipe(pipeName);
        request.clear();
        server = std::thread([&] { ServeAskOnce(pipe, "MAYBE\n", &request); });
        r = PromptDesktopAsk(rd, "garbage.example", "@default ask", 5);
        server.join(); CloseHandle(pipe);
        test(r == -1, "Ask pipe rejects malformed replies");

        pipe = MakeAskPipe(pipeName);
        request.clear();
        g_askServerExePath = L"C:\\Windows\\System32\\NetPenApp.exe";
        server = std::thread([&] { ServeAskOnce(pipe, "ALLOW\n", &request); });
        r = PromptDesktopAsk(rd, "spoof.example", "@default ask", 5);
        server.join(); CloseHandle(pipe);
        test(r == -1 && request.empty(), "Ask pipe ignores a server with the wrong executable path");
        g_askServerExePath = own;

        g_askPipeName = pipeName + L"-absent";
        ULONGLONG absentStart = GetTickCount64();
        r = PromptDesktopAsk(rd, "absent.example", "@default ask", 10);
        test(r == -1 && GetTickCount64() - absentStart < 1000,
             "Missing desktop confirmation endpoint fails closed without waiting for timeout");

        g_askPipeName = pipeName;
        g_stopEvent = CreateEventW(NULL, TRUE, FALSE, NULL);
        pipe = MakeAskPipe(pipeName);
        std::thread stopper([&] { Sleep(200); SetEvent(g_stopEvent); });
        server = std::thread([&] {
            if (!ConnectNamedPipe(pipe, NULL) && GetLastError() != ERROR_PIPE_CONNECTED) return;
            char buf[2048]; DWORD n = 0;
            if (ReadFile(pipe, buf, sizeof(buf) - 1, &n, NULL) && n > 0) {
                WaitForSingleObject(g_stopEvent, 5000);
                DWORD w = 0;
                WriteFile(pipe, "ALLOW\n", 6, &w, NULL);
            }
            DisconnectNamedPipe(pipe);
        });
        ULONGLONG stopStart = GetTickCount64();
        r = PromptDesktopAsk(rd, "stop.example", "@default ask", 10);
        ULONGLONG stopElapsed = GetTickCount64() - stopStart;
        stopper.join(); server.join(); CloseHandle(pipe);
        CloseHandle(g_stopEvent); g_stopEvent = NULL;
        test(r == -1 && stopElapsed < 1500, "Stopping the service wakes an in-flight ask promptly");
        g_askPipeName = L"\\\\.\\pipe\\NetPenPrompt";
    }
    WSACleanup();
    printf("SUMMARY: %d passed, %d failed, %d total\n",count-failed,failed,count);
    return failed ? 1 : 0;
}
