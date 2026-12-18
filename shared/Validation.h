#pragma once
// Both user interfaces share the same save checks and Windows quoting rules.
// 按 Windows 命令行规则引用一个参数，保留空格、双引号及末尾的反斜杠。
static std::wstring QuoteArg(const std::string& value)
{
    std::wstring out = L"\"";
    size_t slashes = 0;
    for (wchar_t c : Utf8ToWide(value)) {
        if (c == L'\\') { ++slashes; continue; }
        out.append(c == L'"' ? (2 * slashes + 1) : slashes, L'\\');
        slashes = 0;
        out += c;
    }
    out.append(2 * slashes, L'\\');
    return out + L"\"";
}

#include "Options.h"

static bool CheckSocks(const std::string& socks, const std::string& user, const std::string& pass, std::string* err) {
    std::string host;
    UINT16 port = 0;
    if (!np_options::Endpoint(socks, host, port)) {
        *err = "请填写 SOCKS5 主机和 1–65535 范围内的端口";
        return false;
    }
    return np_options::Credentials(user, pass, err);
}
