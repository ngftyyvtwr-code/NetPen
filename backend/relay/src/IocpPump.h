#pragma once
// Each direction owns one buffer. Only rearm its read when the peer has
// accepted the entire preceding write. A slow peer cannot grow a pending queue.
#include <condition_variable>
#include <memory>

struct IocpDirection {
    OVERLAPPED recvOp{}, sendOp{};
    char data[16384];
    ULONG size = 0, sent = 0;
    unsigned long long bytes = 0;
    bool eof = false;
};

struct IocpSession {
    std::mutex mu;
    SOCKET socket[2] = {INVALID_SOCKET, INVALID_SOCKET};
    IocpDirection dir[2];
    OVERLAPPED start{};
    unsigned activeOps = 1; // includes the initial packet posted to a worker
    bool failed = false;
    Redirect rd;
    std::string host, decision, rule;
    ULONGLONG startMs = 0;
    HANDLE done = NULL;
    ~IocpSession() { if (done) CloseHandle(done); }
};

static HANDLE g_iocp = NULL;
static std::mutex g_iocpMu;
static std::condition_variable g_iocpIdle;
static std::vector<HANDLE> g_ioWorkers;
static std::unordered_set<IocpSession*> g_sessions;
static bool g_iocpStopping = false;

// Called with the session lock. Outstanding operations still deliver completion
// packets after closesocket. Keep the OVERLAPPEDs and buffers alive until then.
static void IocpCloseLocked(IocpSession& s, bool failed)
{
    if (s.socket[0] == INVALID_SOCKET) return;
    s.failed = failed;
    for (auto& sock : s.socket) {
        closesocket(sock);
        sock = INVALID_SOCKET;
    }
}

static void IocpIssueLocked(IocpSession& s, unsigned i, bool send)
{
    if (s.failed) return;
    auto& d = s.dir[i];
    DWORD flags = 0;
    OVERLAPPED& op = send ? d.sendOp : d.recvOp;
    op = {};
    WSABUF buffer = send ? WSABUF{d.size - d.sent, d.data + d.sent}
                         : WSABUF{(ULONG)sizeof(d.data), d.data};
    int r = send ? WSASend(s.socket[1-i], &buffer, 1, NULL, 0, &op, NULL)
                 : WSARecv(s.socket[i], &buffer, 1, NULL, &flags, &op, NULL);
    if (r == 0 || WSAGetLastError() == WSA_IO_PENDING)
        ++s.activeOps;
    else
        IocpCloseLocked(s, true);
}

// The last callback owns destruction. No helper may unlock or delete a session.
static void IocpOnComplete(IocpSession* s, OVERLAPPED* op, DWORD n, DWORD error)
{
    {
        std::lock_guard<std::mutex> lk(s->mu);
        --s->activeOps;
        if (error) IocpCloseLocked(*s, true);
        if (!s->failed && op == &s->start) {
            IocpIssueLocked(*s, 0, false);
            IocpIssueLocked(*s, 1, false);
        } else if (!s->failed) {
            for (unsigned i = 0; i < 2; ++i) {
                auto& d = s->dir[i];
                if (op == &d.recvOp) {
                    if (!n) {
                        // Half close only after the final write has completed.
                        // The other direction can still deliver a response.
                        d.eof = true;
                        shutdown(s->socket[1-i], SD_SEND);
                    } else {
                        d.size = n;
                        d.sent = 0;
                        IocpIssueLocked(*s, i, true);
                    }
                    break;
                }
                if (op == &d.sendOp) {
                    if (!n || n > d.size - d.sent) {
                        IocpCloseLocked(*s, true);
                    } else {
                        d.sent += n;
                        d.bytes += n;
                        IocpIssueLocked(*s, i, d.sent < d.size);
                    }
                    break;
                }
            }
        }
        if (s->activeOps) return;
        IocpCloseLocked(*s, !(s->dir[0].eof && s->dir[1].eof));
    }

    // Do not hold the session or pool mutex across statistics or disk writes.
    const auto up = s->dir[0].bytes, down = s->dir[1].bytes;
    {
        std::lock_guard<std::mutex> lk(g_mu);
        auto& ps = g_procStats[s->rd.exe.empty() ? "(unknown)" : s->rd.exe];
        ps.bytesUp += up;
        ps.bytesDown += down;
        if (ps.activeConns) --ps.activeConns;
    }
    WriteAudit(s->rd, s->host, s->decision, s->rule, s->failed ? "reset" : "ok",
               up, down, NowMs() - s->startMs);
    {
        std::lock_guard<std::mutex> pool(g_iocpMu);
        g_sessions.erase(s);
        if (s->done) SetEvent(s->done);
        delete s;
        if (g_sessions.empty()) g_iocpIdle.notify_all();
    }
}

static DWORD WINAPI IocpWorker(LPVOID port)
{
    for (;;) {
        DWORD n = 0;
        ULONG_PTR key = 0;
        OVERLAPPED* op = NULL;
        BOOL ok = GetQueuedCompletionStatus(port, &n, &key, &op, INFINITE);
        DWORD error = ok ? ERROR_SUCCESS : GetLastError();
        if (!op) return 0;
        IocpOnComplete(reinterpret_cast<IocpSession*>(key), op, n, error);
    }
}

// The caller owns both sockets until a successful return. Initial reads must
// originate on the long-lived workers, not the short-lived setup thread.
static bool IocpStartSession(SOCKET c, SOCKET u, const Redirect& rd,
                             const std::string& host, const std::string& decision,
                             const std::string& rule, ULONGLONG startMs,
                             size_t initialUp, HANDLE doneEvent)
{
    auto owned = std::make_unique<IocpSession>();
    IocpSession* s = owned.get();
    s->rd = rd;
    s->host = host;
    s->decision = decision;
    s->rule = rule;
    s->startMs = startMs;
    s->dir[0].bytes = initialUp;
    s->socket[0] = c;
    s->socket[1] = u;
    if (doneEvent && !DuplicateHandle(GetCurrentProcess(), doneEvent, GetCurrentProcess(),
                                      &s->done, EVENT_MODIFY_STATE, FALSE, 0)) return false;

    std::lock_guard<std::mutex> pool(g_iocpMu);
    if (g_iocpStopping || !g_running.load()) return false;
    if (!g_iocp) g_iocp = CreateIoCompletionPort(INVALID_HANDLE_VALUE, NULL, 0, 0);
    if (!g_iocp) return false;
    if (g_ioWorkers.empty()) {
        for (int i = 0; i < 4; ++i) {
            HANDLE th = CreateThread(NULL, 0, IocpWorker, g_iocp, 0, NULL);
            if (!th) break;
            g_ioWorkers.push_back(th);
        }
        if (g_ioWorkers.empty()) return false;
    }
    for (auto sock : s->socket)
        if (!CreateIoCompletionPort((HANDLE)sock, g_iocp, (ULONG_PTR)s, 0)) return false;

    g_sessions.insert(s);
    // Serialize initial accounting with the worker's final accounting.
    std::lock_guard<std::mutex> stats(g_mu);
    if (!PostQueuedCompletionStatus(g_iocp, 0, (ULONG_PTR)s, &s->start)) {
        g_sessions.erase(s);
        return false;
    }
    auto& ps = g_procStats[rd.exe.empty() ? "(unknown)" : rd.exe];
    ++ps.conns;
    ++ps.activeConns;
    owned.release();
    return true;
}

static void IocpStopWorkers()
{
    std::unique_lock<std::mutex> pool(g_iocpMu);
    g_iocpStopping = true;
    for (auto* s : g_sessions) {
        std::lock_guard<std::mutex> lk(s->mu);
        IocpCloseLocked(*s, true);
    }
    g_iocpIdle.wait(pool, [] { return g_sessions.empty(); });
    for (size_t i = 0; i < g_ioWorkers.size(); ++i)
        PostQueuedCompletionStatus(g_iocp, 0, 0, NULL);
    for (HANDLE th : g_ioWorkers) {
        WaitForSingleObject(th, INFINITE);
        CloseHandle(th);
    }
    g_ioWorkers.clear();
    if (g_iocp) CloseHandle(g_iocp);
    g_iocp = NULL;
}
