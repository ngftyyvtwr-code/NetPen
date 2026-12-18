#pragma once
#include <bcrypt.h>
#pragma comment(lib, "bcrypt.lib")

namespace np_rules {
// Hash exact bytes, including CRLF and BOM. An absent file is distinct from
// an existing zero-byte file. Only the revision token is returned to the UI.
inline std::string Revision(bool exists, const std::string& bytes)
{
    if (!exists) return "missing";
    BYTE digest[32]{};
    if (bytes.size() > MAXDWORD ||
        BCryptHash(BCRYPT_SHA256_ALG_HANDLE, NULL, 0, (PUCHAR)bytes.data(),
                   (ULONG)bytes.size(), digest, sizeof(digest)) < 0) return {};
    static const char hex[] = "0123456789abcdef";
    std::string value;
    value.reserve(64);
    for (BYTE b : digest) { value += hex[b >> 4]; value += hex[b & 15]; }
    return value;
}

struct Guard {
    HANDLE handle;
    explicit Guard(HANDLE h) : handle(h) {}
    Guard(const Guard&) = delete;
    ~Guard() { if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle); }
};

inline bool Commit(const std::wstring& path, const std::string& data,
                   const std::string& expected, std::string* error)
{
    auto fail = [&](const char* message) { *error = message; return false; };
    if (data.size() > MAXDWORD) return fail("规则文件过大，无法保存。");
    // CREATE_NEW prevents taking ownership of a pre-existing file. Windows
    // closes and removes our own lease even if the editor is terminated.
    Guard lease(CreateFileW((path+L".editing").c_str(), GENERIC_WRITE|DELETE, 0, NULL,
                 CREATE_NEW, FILE_ATTRIBUTE_TEMPORARY|FILE_FLAG_DELETE_ON_CLOSE, NULL));
    if (lease.handle == INVALID_HANDLE_VALUE)
        return fail("无法锁定规则文件。请稍后重试或检查目录权限。");
    std::string current;
    bool exists = false;
    {
        Guard original(CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_DELETE,
                                   NULL,OPEN_EXISTING,FILE_ATTRIBUTE_NORMAL,NULL));
        exists = original.handle != INVALID_HANDLE_VALUE;
        if (!exists && GetLastError() != ERROR_FILE_NOT_FOUND)
            return fail("无法核对规则文件。已取消保存。");
        if (exists) {
            BOOL ok; DWORD n;
            char buffer[8192];
            while ((ok = ReadFile(original.handle,buffer,sizeof(buffer),&n,NULL)) && n)
                current.append(buffer,n);
            if (!ok) return fail("无法读取完整规则文件。已取消保存。");
        }
    }
    if (!expected.empty() && Revision(exists,current) != expected)
        return fail("磁盘上的规则已变化。已保留当前输入，请先核对其他窗口的修改。");
    if (exists && current == data) return true; // a manual reload needs no rewrite
    const std::wstring tmp = path + L"." + std::to_wstring(GetCurrentProcessId()) + L"." +
                             std::to_wstring(GetTickCount64()) + L".tmp";
    bool complete;
    {
        Guard output(CreateFileW(tmp.c_str(),GENERIC_WRITE,0,NULL,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,NULL));
        if (output.handle == INVALID_HANDLE_VALUE) return fail("无法创建临时规则文件，请检查目录权限。");
        DWORD n = 0;
        complete = WriteFile(output.handle,data.data(),(DWORD)data.size(),&n,NULL) &&
                   n == data.size() && FlushFileBuffers(output.handle);
    }
    DWORD flags = MOVEFILE_WRITE_THROUGH | (exists ? MOVEFILE_REPLACE_EXISTING : 0);
    if (!complete || !MoveFileExW(tmp.c_str(), path.c_str(), flags)) {
        DeleteFileW(tmp.c_str());
        return fail("写入规则文件失败，已保留原文件。请检查磁盘空间和目录权限。");
    }
    return true;
}
} // namespace np_rules
