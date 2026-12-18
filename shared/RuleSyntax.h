#pragma once
// One grammar for the desktop, the web API and the relay. Windows UTF-8.
#include <algorithm>
#include <climits>
#include <string>
#include <vector>

namespace np_rules {
enum class Kind { Process, DefaultAction, Timeout, Template, Domain };
struct Entry {
    Kind kind = Kind::Process;
    std::string app, action, argument;
    unsigned number = 0;
};
inline std::string Lower(std::string s) {
    for (char& c : s) if (c >= 'A' && c <= 'Z') c += 'a' - 'A';
    return s;
}
inline std::string MatchKey(std::string s) {
    std::replace(s.begin(), s.end(), '/', '\\');
    return Lower(std::move(s));
}
inline bool Number(const std::string& token, size_t digits, unsigned maxValue, unsigned* n) {
    if (token.empty() || token.size() > digits) return false;
    unsigned value = 0;
    for (char c : token) {
        if (c < '0' || c > '9') return false;
        value = value * 10 + (c - '0');
    }
    if (value == 0 || value > maxValue) return false;
    *n = value;
    return true;
}
inline bool Pattern(std::string p, std::string* normalized) {
    if (p == "*") { *normalized = p; return true; }
    if (!p.empty() && p.back() == '.') p.pop_back();
    if (p.empty() || p.size() > 253) return false;
    size_t label = 0;
    for (size_t i = p.rfind("*.",0) == 0 ? 2 : 0; i < p.size(); ++i) {
        char ch = p[i];
        if (ch == '.') {
            if (!label) return false;
            label = 0;
        } else {
            if (!(ch >= 'a' && ch <= 'z') && !(ch >= 'A' && ch <= 'Z') &&
                !(ch >= '0' && ch <= '9') && ch != '-' && ch != '_') return false;
            if (++label > 63) return false;
        }
    }
    if (!label) return false;
    *normalized = Lower(std::move(p));
    return true;
}
inline bool Action(const std::string& a) {
    return a == "allow" || a == "deny" || a == "ask" || a == "direct";
}
inline bool Tokens(const std::string& line, std::vector<std::string>& words) {
    words.clear();
    size_t i = 0;
    while ((i = line.find_first_not_of(" \t", i)) != std::string::npos) {
        if (words.size() == 4) return false;
        if (line[i] == '"') {
            // Quotes are for process names and paths, including "@app.exe".
            if (!words.empty() && !(words.size() == 1 && words[0] == "@domain") &&
                !(words.size() == 2 && words[0] == "@template")) return false;
            size_t end = line.find('"', i + 1);
            if (end == line.npos || (end+1 < line.size() && line[end+1] != ' ' && line[end+1] != '\t')) return false;
            auto name = line.substr(i+1, end-i-1);
            if (name.find_first_not_of(" \t") == name.npos) return false;
            words.push_back(Lower(std::move(name)));
            i = end + 1;
        } else {
            size_t end = line.find_first_of(" \t", i);
            std::string word = line.substr(i, end-i);
            if (word.find('"') != word.npos) return false;
            words.push_back(Lower(std::move(word)));
            if (end == line.npos) break;
            i = end;
        }
    }
    return !words.empty();
}
template<class Consumer>
inline bool Parse(const std::string& text, std::string* err, Consumer emit) {
    err->clear();
    if (text.size() > INT_MAX || text.find('\0') != text.npos || (!text.empty() &&
        !MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, text.data(), (int)text.size(), NULL, 0))) {
        *err = "规则文件需要使用 UTF-8 编码，不能包含空字符";
        return false;
    }
    size_t from = text.compare(0,3,"\xef\xbb\xbf") == 0 ? 3 : 0;
    size_t row = 0, count = 0;
    std::vector<std::string> t;
    auto fail = [&](const char* msg) {
        *err = "第 " + std::to_string(row) + " 行：" + msg;
        return false;
    };
    while (from < text.size()) {
        ++row;
        auto nl = text.find('\n', from);
        std::string line = text.substr(from, nl-from);
        from = nl == text.npos ? text.size() : nl+1;
        if (nl != text.npos && !line.empty() && line.back() == '\r') line.pop_back();
        if (line.find('\r') != line.npos) return fail("换行符无效，请使用 LF 或 CRLF");
        auto start = line.find_first_not_of(" \t");
        if (start == line.npos || line[start] == '#') continue;
        if (!Tokens(line,t)) return fail("请检查进程名、引号和字段间的空格");
        Entry e;
        if (line[start] != '@') {
            if (t.size() < 2) return fail("缺少进程策略");
            e.app = MatchKey(t[0]);
            e.action = t[1];
            if (e.action == "proxy") {
                if (t.size() != 3 || !Number(t[2],5,65535,&e.number))
                    return fail("proxy 端口应为 1–65535 的整数");
            } else if (t.size() != 2 || (e.action != "block" && e.action != "direct"))
                return fail("请使用 proxy 端口、block 或 direct");
            ++count;
        } else if (t[0] == "@default") {
            if (t.size() != 2 || !Action(t[1])) return fail("@default 需要 allow、deny、ask 或 direct");
            e.kind = Kind::DefaultAction;
            e.action = t[1];
        } else if (t[0] == "@ask-timeout") {
            if (t.size() != 2 || !Number(t[1],2,60,&e.number)) return fail("@ask-timeout 需要 1–60 秒");
            e.kind = Kind::Timeout;
        } else if (t[0] == "@template") {
            if (t.size()!=3 || (t[1]!="codex" && t[1]!="claude" && t[1]!="cursor"))
                return fail("@template 需要 codex、claude 或 cursor 及进程名");
            e.kind = Kind::Template;
            e.app = MatchKey(t[2]);
            e.argument = t[1];
        } else if (t[0] == "@domain") {
            if (t.size()!=4 || !Pattern(t[2],&e.argument) || !Action(t[3]))
                return fail("@domain 需要进程名、域名及 allow、deny、ask 或 direct");
            e.kind = Kind::Domain;
            e.app = MatchKey(t[1]);
            e.action = t[3];
        } else return fail("未知指令，支持 @default、@ask-timeout、@template 和 @domain");
        if (!emit(std::move(e))) return fail("无法生成域名策略");
    }
    if (!count) { *err = "请至少保留一条有效的进程规则"; return false; }
    return true;
}
} // namespace np_rules

inline bool ValidateRules(const std::string& text, std::string* err) {
    return np_rules::Parse(text, err, [](const np_rules::Entry&) { return true; });
}
