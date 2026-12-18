// Autostart command builder tests. Does not touch the registry.
#include "../desktop/NetPenApp.cpp"

int main() {
    int checks = 0, failed = 0;
    auto check = [&](bool ok, const char* label) {
        ++checks;
        printf("%s  %s\n", ok ? "PASS" : "FAIL", label);
        if (!ok) ++failed;
    };
    std::wstring exe = L"D:\\Tools\\NetPen\\NetPenApp.exe";
    std::wstring defDir = L"C:\\ProgramData\\NetPen";
    std::wstring c1 = BuildAutostartCommand(exe, defDir);
    check(c1 == L"\"D:\\Tools\\NetPen\\NetPenApp.exe\" --no-prompt --minimized", "Default command quotes exe and adds --no-prompt --minimized");
    std::wstring c2 = BuildAutostartCommand(exe, L"D:\\My Data\\NetPen");
    check(c2 == L"\"D:\\Tools\\NetPen\\NetPenApp.exe\" --no-prompt --minimized --data-dir \"D:\\My Data\\NetPen\"",
          "Custom data dir is preserved with quoting");
    check(BuildAutostartCommand(L"C:\\a b\\NetPenApp.exe", defDir).find(L"\"C:\\a b\\NetPenApp.exe\" ") == 0,
          "Paths with spaces stay inside quotes");
    auto trailing = BuildAutostartCommand(exe,L"D:\\路径 空格\\");
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(trailing.c_str(), &argc);
    check(argv && argc == 5 && std::wstring(argv[4]) == L"D:\\路径 空格\\", "Trailing slash of custom data directory survives round trip");
    if (argv) LocalFree(argv);
    check(!ExtensionPreference(ERROR_FILE_NOT_FOUND,1) && !ExtensionPreference(ERROR_ACCESS_DENIED,1),
          "Missing or inaccessible extension preference is off");
    check(ExtensionPreference(ERROR_SUCCESS,1) && !ExtensionPreference(ERROR_SUCCESS,0) && !ExtensionPreference(ERROR_SUCCESS,2),
          "Only an explicit saved opt-in enables registration");
    printf("SUMMARY: %d passed, %d failed, %d total\n", checks - failed, failed, checks);
    return failed ? 1 : 0;
}