// Accelerator adapter parser tests. Includes the desktop source directly and never starts a service.
#include "../desktop/NetPenApp.cpp"

namespace atest {
    int checks = 0, failures = 0;
    void check(bool ok, const char* label, const std::string& actual = {}) {
        ++checks;
        printf("%s  %s\n", ok ? "PASS" : "FAIL", label);
        if (!ok) {
            ++failures;
            if (!actual.empty()) printf("      received [%s]\n", actual.c_str());
        }
    }
    void yaml() {
        const std::string cfg =
            "proxies:\n"
            "  - name: a\n"
            "    port: 5428\n"
            "\"mixed-port\": 9674\n"
            "socks-port: 9675\n"
            "port: 9676\n";
        check(FindYamlPort(cfg, "mixed-port") == 9674, "Top-level quoted mixed-port is parsed", std::to_string(FindYamlPort(cfg, "mixed-port")));
        check(FindYamlPort(cfg, "socks-port") == 9675, "Top-level socks-port is parsed");
        check(FindYamlPort(cfg, "port") == 9676, "Nested proxy port is ignored; top-level port used", std::to_string(FindYamlPort(cfg, "port")));
        check(FindYamlPort("mixed-port: 0\nsocks-port: 7898\n", "mixed-port") == 0, "Zero mixed-port treated as disabled");
        check(FindYamlPort("  mixed-port: 7897\n", "mixed-port") == 0, "Indented key ignored");

        std::wstring src;
        int p = DetectYamlMixedPort("port: 7890\nsocks-port: 7891\nmixed-port: 7892\n", &src, L"测试");
        check(p == 7892 && src.find(L"mixed-port") != std::wstring::npos, "mixed-port preferred over socks-port/port");
        p = DetectYamlMixedPort("port: 7890\nsocks-port: 7891\nmixed-port: 0\n", &src, L"测试");
        check(p == 7891 && src.find(L"socks-port") != std::wstring::npos, "socks-port used when mixed-port disabled");
        p = DetectYamlMixedPort("mixedPort: 7893\n", &src, L"测试");
        check(p == 7893, "camelCase mixedPort supported for Mihomo Party");
    }
    void json() {
        const std::string prefs = "{\"mixed-port\":7897,\"socks-port\":7898,\"autoRun\":true}";
        check(FindJsonIntAfter(prefs, "mixed-port") == 7897, "ZiYouMao shared_preferences mixed-port");
        check(FindJsonIntAfter(prefs, "socks-port") == 7898, "ZiYouMao shared_preferences socks-port");

        const std::string obj =
            "{\n"
            "  \"Inbound\": {\n"
            "    \"LocalPort\": 10808,\n"
            "    \"Protocol\": \"socks\",\n"
            "    \"UdpEnabled\": true\n"
            "  },\n"
            "  \"Other\": { \"LocalPort\": 9999 }\n"
            "}\n";
        std::wstring src;
        check(DetectV2rayNInboundPort(obj, &src) == 10808, "v2rayN 7.x single Inbound object");
        const std::string arr =
            "{\"Inbound\": [\n"
            " {\"LocalPort\": 10809, \"Protocol\": \"http\"},\n"
            " {\"LocalPort\": 10808, \"Protocol\": \"socks\", \"User\": \"u\", \"Pass\": \"p\"},\n"
            " {\"LocalPort\": 2080, \"Protocol\": \"mixed\"}\n"
            "], \"GuiItem\": {\"AutoRun\": false}}";
        check(DetectV2rayNInboundPort(arr, &src) == 2080, "v2rayN array Inbound prefers mixed over socks/http");
        const std::string httpOnly = "{\"Inbound\": [{\"LocalPort\": 8080, \"Protocol\": \"http\"}]}";
        check(DetectV2rayNInboundPort(httpOnly, &src) == 0, "HTTP-only v2rayN inbound is not treated as SOCKS5");
        const std::string oldKey = "{\"SocksPort\": 10810}";
        check(DetectV2rayNInboundPort(oldKey, &src) == 10810, "Legacy SocksPort fallback");
    }
    void tyty() {
        const std::string enc = "PiACKQkYQR8HPVZjXEFTUk4kLAQ8K3wvJANZaXQLAgVgSDU5MBxxclx5AFF/LTwqJ0cQPygUdk1TUBwGLGYzFxgcDyEkeW13eHx/JRBANm4SVTh1YmV2Mgc5Jl9vAlNHdFo=";
        std::string plain;
        check(DecodeTytyConfig(enc, &plain), "Tyty Base64+XOR config decodes");
        std::wstring src;
        check(DetectYamlMixedPort(plain, &src, L"Tyty") == 9674, "Tyty mixed-port 9674 parsed from encrypted config", std::to_string(DetectYamlMixedPort(plain, &src, L"Tyty")));
        check(FindYamlPort(plain, "port") == 9676, "Tyty nested proxy port ignored");
        std::string raw;
        check(DecodeTytyConfig("mixed-port: 7890\n", &raw) && DetectYamlMixedPort(raw, &src, L"Tyty") == 7890, "Plain YAML Tyty config also accepted");
        check(!DecodeTytyConfig("not-base64!!", &raw), "Invalid Base64 rejected");
    }
    void catalog() {
        const auto& list = Accelerators();
        auto find = [&](const wchar_t* key) -> const AcceleratorSpec* {
            for (const auto& a : list) if (a.key == key) return &a;
            return nullptr;
        };
        const AcceleratorSpec* z = find(L"ziyoumao");
        const AcceleratorSpec* t = find(L"tyty");
        const AcceleratorSpec* v = find(L"v2rayn");
        check(z && z->defaultPort == 7897 && z->name == L"自由猫", "Catalog: 自由猫 7897");
        check(t && t->defaultPort == 9674 && t->name == L"Tyty", "Catalog: Tyty 9674");
        check(v && v->defaultPort == 10808 && v->exes[0] == L"v2rayn.exe", "Catalog: v2rayN 10808");
        check(find(L"clashverge") && find(L"clashwin") && find(L"mihomoparty") && find(L"flclash") && find(L"nekoray") && find(L"shadowsocks"),
              "Catalog: mainstream accelerators present");
    }
    void choices() {
        const auto& list = Accelerators();
        check(list.size() == 9, "Selector exposes all 9 adapted accelerators", std::to_string(list.size()));
        std::wstring running = AcceleratorMenuLabel(list[0], 7897, true);
        std::wstring stopped = AcceleratorMenuLabel(list[1], 9674, false);
        check(running.find(L"自由猫") != std::wstring::npos && running.find(L"127.0.0.1:7897") != std::wstring::npos && running.find(L"运行中") != std::wstring::npos,
              "Selector label shows name, port and running state");
        check(stopped.find(L"Tyty") != std::wstring::npos && stopped.find(L"127.0.0.1:9674") != std::wstring::npos && stopped.find(L"未运行") != std::wstring::npos,
              "Selector label shows stopped accelerator state");
        bool portsOk = true;
        for (const auto& a : list) {
            int p = AcceleratorChoicePort(a);
            if (p <= 0 || p > 65535) portsOk = false;
        }
        check(portsOk, "Every selector option resolves to a valid local port (config or default fallback)");
    }
}

int main() {
    atest::yaml();
    atest::json();
    atest::tyty();
    atest::catalog();
    atest::choices();
    printf("SUMMARY: %d passed, %d failed, %d total\n", atest::checks - atest::failures, atest::failures, atest::checks);
    return atest::failures ? 1 : 0;
}