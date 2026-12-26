package com.netpen.mobile;

import android.content.Context;
import android.content.SharedPreferences;

import java.util.ArrayList;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;

/** 本地配置（SharedPreferences）。 */
public final class Prefs {
    private Prefs() {}

    private static SharedPreferences sp(Context c) {
        return c.getApplicationContext().getSharedPreferences("netpen_mobile", Context.MODE_PRIVATE);
    }

    // ---- 本机分流上游 ----
    public static final String MODE_AUTO = "auto";
    public static final String MODE_MANUAL = "manual";

    public static String upstreamMode(Context c) { return sp(c).getString("upstream_mode", MODE_MANUAL); }
    public static void setUpstreamMode(Context c, String m) { sp(c).edit().putString("upstream_mode", m).apply(); }

    public static String manualHost(Context c) { return sp(c).getString("manual_host", ""); }
    public static int manualPort(Context c) { return sp(c).getInt("manual_port", 7890); }
    public static String manualUser(Context c) { return sp(c).getString("manual_user", ""); }
    public static String manualPass(Context c) { return sp(c).getString("manual_pass", ""); }
    public static void setManual(Context c, String host, int port, String user, String pass) {
        sp(c).edit().putString("manual_host", host).putInt("manual_port", port)
                .putString("manual_user", user).putString("manual_pass", pass).apply();
    }

    // 自动发现到的电脑（借用电脑 NetPen 上游）：
    // 手机连电脑中继 autoHost:autoRelayPort，中继再转给电脑 127.0.0.1:<upstream>
    public static String autoHost(Context c) { return sp(c).getString("auto_host", ""); }
    public static int autoHttpPort(Context c) { return sp(c).getInt("auto_http_port", 8788); }
    public static int autoRelayPort(Context c) { return sp(c).getInt("auto_relay_port", 8789); }
    public static String autoUpstream(Context c) { return sp(c).getString("auto_upstream", ""); }
    public static String autoName(Context c) { return sp(c).getString("auto_name", ""); }
    public static String autoToken(Context c) { return sp(c).getString("auto_token", ""); }
    /** 电脑上报的公网地址（域名或公网 IP）：用于异地自动切换 + 手动连接框自动填写。 */
    public static String autoPublicHost(Context c) { return sp(c).getString("auto_public_host", ""); }
    public static void setAutoPublicHost(Context c, String host) {
        sp(c).edit().putString("auto_public_host", host == null ? "" : host).apply();
    }
    /** 上次成功使用的局域网地址（从公网地址回家时自动切回用）。 */
    public static String autoLanHost(Context c) { return sp(c).getString("auto_lan_host", ""); }
    public static void setAutoLanHost(Context c, String host) {
        sp(c).edit().putString("auto_lan_host", host == null ? "" : host).apply();
    }
    /** 电脑中继（SOCKS5 8789）的账号密码：桥接 v1.1 起强制认证，配对/同步时自动获取。 */
    public static String autoRelayUser(Context c) { return sp(c).getString("auto_relay_user", ""); }
    public static String autoRelayPass(Context c) { return sp(c).getString("auto_relay_pass", ""); }
    public static void setAutoRelayAuth(Context c, String user, String pass) {
        sp(c).edit().putString("auto_relay_user", user == null ? "" : user)
                .putString("auto_relay_pass", pass == null ? "" : pass).apply();
    }
    public static void setAuto(Context c, String host, int httpPort, int relayPort, String upstream, String name, String token) {
        sp(c).edit().putString("auto_host", host).putInt("auto_http_port", httpPort).putInt("auto_relay_port", relayPort)
                .putString("auto_upstream", upstream).putString("auto_name", name).putString("auto_token", token).apply();
    }
    public static void clearAuto(Context c) {
        sp(c).edit().remove("auto_host").remove("auto_token").remove("auto_upstream").remove("auto_name")
                .remove("auto_relay_user").remove("auto_relay_pass").apply();
    }

    // ---- 接管的应用及策略：pkg|1;pkg2|3 (1 代理, 2 直连, 3 禁止) ----
    public static LinkedHashMap<String, Integer> appPolicies(Context c) {
        LinkedHashMap<String, Integer> map = new LinkedHashMap<>();
        String raw = sp(c).getString("app_policies", "");
        if (raw == null || raw.isEmpty()) return map;
        for (String part : raw.split(";")) {
            int i = part.lastIndexOf('|');
            if (i <= 0) continue;
            try {
                map.put(part.substring(0, i), Integer.parseInt(part.substring(i + 1)));
            } catch (Exception ignored) {}
        }
        return map;
    }

    public static void saveAppPolicies(Context c, Map<String, Integer> map) {
        StringBuilder sb = new StringBuilder();
        for (Map.Entry<String, Integer> e : map.entrySet()) {
            if (sb.length() > 0) sb.append(';');
            sb.append(e.getKey()).append('|').append(e.getValue());
        }
        sp(c).edit().putString("app_policies", sb.toString()).apply();
    }

    public static int appPolicy(Context c, String pkg) {
        Integer v = appPolicies(c).get(pkg);
        return v == null ? RuleEngine.PROXY : v;
    }

    public static List<String> tunnelPackages(Context c) {
        return new ArrayList<>(appPolicies(c).keySet());
    }

    // ---- 域名规则 ----
    public static String domainRules(Context c) {
        return sp(c).getString("domain_rules",
                "# 每行：域名模式 策略(proxy/direct/block)\n# *.openai.com proxy\n# *.google.com proxy\n# *.baidu.com direct\n");
    }
    public static void setDomainRules(Context c, String text) { sp(c).edit().putString("domain_rules", text).apply(); }

    // ---- 远程管理（电脑 NetPen） ----
    public static String remoteHost(Context c) { return sp(c).getString("remote_host", ""); }
    public static int remotePort(Context c) { return sp(c).getInt("remote_port", 8788); }
    public static String remoteToken(Context c) { return sp(c).getString("remote_token", ""); }
    public static String remoteName(Context c) { return sp(c).getString("remote_name", ""); }
    public static void setRemote(Context c, String host, int port, String token, String name) {
        sp(c).edit().putString("remote_host", host).putInt("remote_port", port)
                .putString("remote_token", token).putString("remote_name", name).apply();
    }
    public static void clearRemote(Context c) {
        sp(c).edit().remove("remote_host").remove("remote_token").remove("remote_name").apply();
    }
}