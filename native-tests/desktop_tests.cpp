// Console entry only. Do not call the GUI entry, relay, network or service helpers.
// Build with run.cmd. Pass an optional alternate source directory to compare versions.
#ifdef NETPEN_OTHER_SOURCE
#include <NetPenApp.cpp>
#else
#include "../desktop/NetPenApp.cpp"
#endif

namespace test {
    int checks = 0;
    int failures = 0;
    void check(bool ok, const char* label, const std::string& actual = {}) {
        ++checks;
        printf("%s  %s\n", ok ? "PASS" : "FAIL", label);
        if (!ok) {
            ++failures;
            if (!actual.empty()) {
                std::string printable;
                for (char c : actual) {
                    if (c == '\n') printable += "\\n";
                    else if (c == '\r') printable += "\\r";
                    else if (c == '\t') printable += "\\t";
                    else printable += c;
                    if (printable.size() >= 360) { printable += "..."; break; }
                }
                printf("      received [%s]\n", printable.c_str());
            }
        }
    }

    void rules() {
        const std::wstring path = L"\"C:\\Program Files\\Work\\app.exe\" direct";
        const std::wstring policy = path + L"\r\napp.exe proxy 1080\r\n";
        const auto norm = CanonicalizeRulesText(policy);
        check(norm.find(path) < norm.find(L"app.exe proxy 1080") &&
              norm.find(L"app.exe proxy 1080") != std::wstring::npos,
              "First-match order: path direct before generic proxy", WideToUtf8(norm));
        const auto comments = CanonicalizeRulesText(
            L"\uFEFF# ========== 工作组\n\n  # 手写注释  \r\napp.exe block\napp.exe block\n");
        check(comments == L"# ========== 工作组\r\n\r\n  # 手写注释  \r\napp.exe block\r\napp.exe block\r\n",
              "Remove initial BOM; retain headings, spaces, blank and repeated lines", WideToUtf8(comments));
        check(CanonicalizeRulesText(comments) == comments, "Normalization is idempotent");
        const auto blank = CanonicalizeRulesText(L"");
        check(blank.empty(), "No synthetic rules or sections in an empty editor", WideToUtf8(blank));
        const auto fixture = L"# first\r\n" + path + L"\r\nAPP.EXE proxy 1080\r\n"
            L"\"D:/Data/app.exe\" block\r\nother.exe direct\r\n";
        const auto merged = MergeRuleIntoText(fixture, L"app.exe", L"block");
        const auto lower = LowerW(merged);
        check(merged.find(path) != std::wstring::npos && merged.find(L"\"D:/Data/app.exe\" block") != std::wstring::npos,
              "Updating a generic name retains both same-name full paths", WideToUtf8(merged));
        check(lower.find(L"app.exe proxy") == std::wstring::npos &&
              lower.find(L"\napp.exe block") != std::wstring::npos && merged.find(L"other.exe direct") != std::wstring::npos,
              "Update the requested name case-insensitively and retain unrelated rules", WideToUtf8(merged));
        const auto added = MergeRuleIntoText(L"", L"测试 App.exe", L"proxy 7897");
        check(added.find(L"\"测试 App.exe\" proxy 7897") != std::wstring::npos,
              "Quote process names with spaces", WideToUtf8(added));
        const auto removed = RemoveExeFromText(fixture, L"app.exe");
        check(removed.find(path) != std::wstring::npos && removed.find(L"\"D:/Data/app.exe\" block") != std::wstring::npos,
              "Removing a generic name retains both same-name full paths", WideToUtf8(removed));
        check(removed.find(L"APP.EXE proxy") == std::wstring::npos && removed.find(L"# first") != std::wstring::npos &&
              removed.find(L"other.exe direct") != std::wstring::npos, "Remove case-insensitive match only", WideToUtf8(removed));
    }

    void validation() {
        auto valid = [](const std::string& input, bool expected, const char* label) {
            std::string err;
            bool ok = ValidateRules(input, &err);
            check(ok == expected && (ok || !err.empty()), label, err.empty() ? input : err);
        };
        valid("\xEF\xBB\xBF# note\n\"C:\\App Folder\\测试.exe\" direct\nx.exe\tBLOCK\r\n", true,
              "Accept BOM, UTF-8 path, comments and action case variants");
        valid("a.exe proxy 1\nb.exe proxy 65535", true, "Accept inclusive port bounds");
        valid("a.exe proxy 0", false, "Reject zero port");
        valid("a.exe proxy 65536", false, "Reject port overflow");
        valid("a.exe proxy 80x", false, "Reject partial port number");
        valid("a.exe proxy", false, "Reject missing port");
        valid("a.exe direct 42", false, "Reject extra argument");
        valid("\"a.exe direct", false, "Reject unclosed quotes");
        valid("\"\" block", false, "Reject empty process name");
        valid("# only a comment\r\n\r\n", false, "Reject zero active rules, as required by relay");
        std::string err;
        bool ok = ValidateRules("# note\nx.exe direct\nz.exe unknown\n", &err);
        check(!ok && err.find('3') != std::string::npos, "Report first invalid physical line", err);
    }

    void tail(const std::string& input, int count, const std::string& expected, const char* label) {
        const auto name = L"test-log-" + std::to_wstring(GetCurrentProcessId()) + L".tmp";
        HANDLE f = CreateFileW(name.c_str(), GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                              nullptr, CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY, nullptr);
        if (f == INVALID_HANDLE_VALUE) { check(false, "Could not create test fixture"); return; }
        DWORD wrote = 0;
        const bool written = WriteFile(f, input.data(), (DWORD)input.size(), &wrote, nullptr) && wrote == input.size();
        CloseHandle(f);
        auto result = ReadFileTail(name, count);
        if (!DeleteFileW(name.c_str())) check(false, "Could not release test fixture");
        check(written && result == expected, label, result);
    }
    void logs() {
        tail("", 2, "", "Empty log");
        tail("ok", 200, "ok", "Short log below limit");
        tail("one\ntwo\nthree\n", 2, "two\nthree\n", "Last two lines ending in LF");
        tail("one\ntwo\nthree", 2, "two\nthree", "Last two lines without final newline");
        tail("a\r\nb\r\n日志", 1, "日志", "Single UTF-8 line without final newline");
        tail("a\r\nb\r\nc\r\n", 2, "b\r\nc\r\n", "Last two lines ending in CRLF");
        tail("a\n\nb\n", 2, "\nb\n", "Empty interior lines count");
        std::string expected;
        for (int i = 1; i <= 200; ++i) expected += (i == 1 ? "" : "\n") + std::to_string(i);
        tail("extra\n" + expected, 200, expected, "200-line UI limit on open ended log");
        tail(std::string(9000, 'a') + "\nend\n", 1, "end\n", "Previous line crosses 8 KiB boundary");
    }

    void units() {
        for (const auto& item : std::vector<std::pair<unsigned long long, std::wstring>>{
                 {1ull << 10, L"KB"}, {1ull << 20, L"MB"}, {1ull << 30, L"GB"}}) {
            const auto label = "Byte display unit " + WideToUtf8(item.second);
            const auto shown = FmtBytes(item.first);
            check(shown.find(item.second) != std::wstring::npos, label.c_str(), WideToUtf8(shown));
        }
    }

    void portalUrl() {
        check(netfix::LooksLikePortalUrl(L"https://10.0.5.112/index_1.html?wlanuserip=1.2.3.4&wlanacname=NH-ME60"),
              "Portal URL: campus login page accepted");
        check(netfix::LooksLikePortalUrl(L"http://1.1.1.1/login.html"), "Portal URL: plain http IP page accepted");
        check(netfix::LooksLikePortalUrl(L"http://wlan.portal.edu.cn:8080/eportal/index.jsp"), "Portal URL: host with port accepted");
        check(!netfix::LooksLikePortalUrl(L"http://www.msftconnecttest.com/redirect"),
              "Portal URL: msftconnecttest redirect rejected (would land on msn)");
        check(!netfix::LooksLikePortalUrl(L"https://www.msn.cn/zh-cn"), "Portal URL: msn rejected");
        check(!netfix::LooksLikePortalUrl(L"https://go.microsoft.com/fwlink/?LinkID=219472"), "Portal URL: microsoft/go redirect rejected");
        check(!netfix::LooksLikePortalUrl(L"javascript:alert(1)"), "Portal URL: non-http scheme rejected");
    }
}

int main() {
    test::rules();
    test::validation();
    test::logs();
    test::units();
    test::portalUrl();
    printf("SUMMARY: %d passed, %d failed, %d total\n", test::checks-test::failures, test::failures, test::checks);
    return test::failures ? 1 : 0;
}
