#pragma once
#include "RuleSyntax.h"

namespace np_options {
// Parse without resolving the host or opening a socket. Accept bracketed IPv6
// and the existing unbracketed form, using the last colon for the port.
inline bool Endpoint(const std::string& text, std::string& host, UINT16& port, bool ipv6 = true) {
    const auto pos = text.rfind(':');
    unsigned value = 0;
    if (pos == text.npos || pos == 0 ||
        !np_rules::Number(text.substr(pos + 1), 5, 65535, &value)) return false;
    std::string candidate = text.substr(0, pos);
    if (candidate.find_first_of(" \t\r\n\"/\\?#@") != candidate.npos ||
        candidate.find('\0') != candidate.npos) return false;
    if (candidate.find_first_of("[]:") != candidate.npos) {
        if (!ipv6) return false;
        if (candidate.front() == '[' && candidate.back() == ']')
            candidate = candidate.substr(1, candidate.size() - 2);
        const auto zone = candidate.find('%');
        if (zone != candidate.npos && (zone + 1 == candidate.size() ||
            candidate.find_first_not_of("0123456789", zone + 1) != candidate.npos)) return false;
        IN6_ADDR bytes{};
        if (InetPtonA(AF_INET6, candidate.substr(0,zone).c_str(), &bytes) != 1) return false;
    }
    host = std::move(candidate);
    port = static_cast<UINT16>(value);
    return true;
}

inline bool Credentials(const std::string& user, const std::string& pass, std::string* err) {
    if(user.empty()&&!pass.empty()){*err="填写密码时也请填写用户名";return false;}
    if(user.size()>255||pass.size()>255) {*err="用户名和密码各自不能超过 255 字节";return false;}
    if(user.find_first_of("\r\n\0",0,3)!=user.npos||pass.find_first_of("\r\n\0",0,3)!=pass.npos) {
        *err="用户名和密码不能包含换行或空字符";return false;
    }
    return true;
}
} // namespace np_options
