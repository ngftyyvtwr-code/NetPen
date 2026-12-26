package com.netpen.mobile;

import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageInfo;
import android.net.TrafficStats;
import android.net.VpnService;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.ByteArrayOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.net.ServerSocket;
import java.net.Socket;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.Iterator;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;

/**
 * 「随身智能体」插件接口：仅监听本机回环 127.0.0.1:8799 的轻量 HTTP 服务。
 * 供手机上的 AI 智能体（默认只允许包名 com.pocketagent.pocket_agent 及 adb shell）调用，
 * 用来查询 / 控制 NetPen 手机版：本机分流开关、域名规则、接管应用、远程管理电脑上的 NetPen。
 * 不对外网暴露，也不做任何内网穿透。
 */
public class PluginServer {
    private static final String TAG = "NetPen";
    public static final int PORT = 8799;
    public static final String VERSION = "1.0";
    /** 智能体 App 的包名白名单 */
    private static final String AGENT_PKG = "com.pocketagent.pocket_agent";

    private static Context appCtx;
    private static volatile boolean started = false;
    private static volatile ServerSocket serverSocket;
    private static volatile String listenError = "";

    public static synchronized void start(Context ctx) {
        if (started) return;
        try { appCtx = ctx.getApplicationContext(); } catch (Throwable t) { appCtx = ctx; }
        started = true;
        Thread t = new Thread(new Runnable() {
            public void run() { serve(); }
        }, "NetPenPluginServer");
        t.setDaemon(true);
        t.start();
    }

    public static boolean isRunning() {
        return serverSocket != null && !serverSocket.isClosed();
    }

    private static void serve() {
        for (int attempt = 0; attempt < 5 && serverSocket == null; attempt++) {
            try {
                ServerSocket ss = new ServerSocket();
                ss.setReuseAddress(true);
                ss.bind(new InetSocketAddress(InetAddress.getByName("127.0.0.1"), PORT), 16);
                serverSocket = ss;
                listenError = "";
                android.util.Log.i(TAG, "plugin server listening on 127.0.0.1:" + PORT);
            } catch (Throwable e) {
                listenError = String.valueOf(e);
                android.util.Log.w(TAG, "plugin server bind failed: " + e);
                try { Thread.sleep(1000); } catch (Exception ignored) {}
            }
        }
        if (serverSocket == null) return;
        while (true) {
            try {
                final Socket c = serverSocket.accept();
                Thread h = new Thread(new Runnable() {
                    public void run() { handle(c); }
                }, "NetPenPluginConn");
                h.setDaemon(true);
                h.start();
            } catch (Throwable e) {
                if (serverSocket == null || serverSocket.isClosed()) return;
                android.util.Log.w(TAG, "plugin accept err: " + e);
                try { Thread.sleep(200); } catch (Exception ignored) {}
            }
        }
    }

    // ---------------------------------------------------------------- 连接处理

    private static void handle(Socket c) {
        try {
            c.setSoTimeout(20000);
            InputStream in = c.getInputStream();
            ByteArrayOutputStream raw = new ByteArrayOutputStream();
            byte[] buf = new byte[4096];
            int headerEnd = -1;
            while (headerEnd < 0 && raw.size() < 131072) {
                int n = in.read(buf);
                if (n <= 0) break;
                raw.write(buf, 0, n);
                byte[] arr = raw.toByteArray();
                int from = Math.max(0, arr.length - n - 3);
                for (int i = from; i <= arr.length - 4; i++) {
                    if (arr[i] == '\r' && arr[i + 1] == '\n' && arr[i + 2] == '\r' && arr[i + 3] == '\n') {
                        headerEnd = i + 4;
                        break;
                    }
                }
            }
            if (headerEnd < 0) {
                send(c, 400, "{\"ok\":false,\"error\":\"请求格式不正确\"}");
                return;
            }
            byte[] all = raw.toByteArray();
            String headText = new String(all, 0, headerEnd - 4, StandardCharsets.US_ASCII);
            String[] lines = headText.split("\r\n");
            if (lines.length == 0) {
                send(c, 400, "{\"ok\":false,\"error\":\"请求为空\"}");
                return;
            }
            String[] rl = lines[0].trim().split(" ");
            if (rl.length < 2) {
                send(c, 400, "{\"ok\":false,\"error\":\"请求行不正确\"}");
                return;
            }
            String method = rl[0].toUpperCase(Locale.US);
            String target = rl[1];
            String path = target;
            String query = "";
            int qi = target.indexOf('?');
            if (qi >= 0) { path = target.substring(0, qi); query = target.substring(qi + 1); }
            if (path.length() > 1 && path.endsWith("/")) path = path.substring(0, path.length() - 1);

            Map<String, String> headers = new HashMap<String, String>();
            for (int i = 1; i < lines.length; i++) {
                int ci = lines[i].indexOf(':');
                if (ci > 0) headers.put(lines[i].substring(0, ci).trim().toLowerCase(Locale.US), lines[i].substring(ci + 1).trim());
            }
            int contentLength = 0;
            try { contentLength = Integer.parseInt(headers.getOrDefault("content-length", "0").trim()); } catch (Exception ignored) {}
            if (contentLength < 0 || contentLength > 512 * 1024) {
                send(c, 413, "{\"ok\":false,\"error\":\"请求内容过大\"}");
                return;
            }
            byte[] bodyBytes = new byte[contentLength];
            int have = all.length - headerEnd;
            if (have > 0) System.arraycopy(all, headerEnd, bodyBytes, 0, Math.min(have, contentLength));
            int got = Math.min(have, contentLength);
            while (got < contentLength) {
                int n = in.read(bodyBytes, got, contentLength - got);
                if (n <= 0) break;
                got += n;
            }
            String bodyText = new String(bodyBytes, 0, got, StandardCharsets.UTF_8);

            if (!callerAllowed(c)) {
                android.util.Log.w(TAG, "plugin 拒绝未授权调用者");
                send(c, 403, "{\"ok\":false,\"error\":\"此 NetPen 插件接口仅允许手机上的随身智能体（com.pocketagent.pocket_agent）调用\"}");
                return;
            }

            JSONObject resp;
            try {
                resp = route(method, path, query, bodyText);
            } catch (Throwable t) {
                android.util.Log.w(TAG, "plugin route err: " + t);
                resp = new JSONObject();
                resp.put("ok", false);
                resp.put("error", "插件处理失败：" + t);
            }
            int code = resp.optBoolean("ok", false) ? 200 : (resp.has("status") ? resp.optInt("status", 400) : 400);
            resp.remove("status");
            send(c, code, resp.toString());
        } catch (Throwable t) {
            android.util.Log.w(TAG, "plugin handle err: " + t);
        } finally {
            try { c.close(); } catch (Exception ignored) {}
        }
    }

    /** 只有本应用自己、随身智能体（及 adb shell 便于调试）能访问；无法判定调用方时放行（接口只绑定回环地址）。 */
    private static boolean callerAllowed(Socket c) {
        try {
            android.net.ConnectivityManager cm = (android.net.ConnectivityManager) appCtx.getSystemService(Context.CONNECTIVITY_SERVICE);
            int uid = cm.getConnectionOwnerUid(6 /* IPPROTO_TCP */,
                    new InetSocketAddress(c.getLocalAddress(), c.getLocalPort()),
                    new InetSocketAddress(c.getInetAddress(), c.getPort()));
            if (uid < 0) return true;
            int my = android.os.Process.myUid();
            if (uid == my || uid == 2000 || uid == 0) return true;
            try {
                PackageInfo pi = appCtx.getPackageManager().getPackageInfo(AGENT_PKG, 0);
                if (uid == pi.applicationInfo.uid) return true;
            } catch (Exception ignored) {}
            return false;
        } catch (Throwable t) {
            return true;
        }
    }

    private static void send(Socket c, int code, String json) {
        try {
            byte[] b = json.getBytes(StandardCharsets.UTF_8);
            String reason = code == 200 ? "OK" : code == 400 ? "Bad Request" : code == 403 ? "Forbidden"
                    : code == 404 ? "Not Found" : code == 413 ? "Payload Too Large" : "Error";
            String head = "HTTP/1.1 " + code + " " + reason + "\r\n"
                    + "Content-Type: application/json; charset=utf-8\r\n"
                    + "Content-Length: " + b.length + "\r\n"
                    + "Cache-Control: no-store\r\n"
                    + "Connection: close\r\n\r\n";
            OutputStream os = c.getOutputStream();
            os.write(head.getBytes(StandardCharsets.US_ASCII));
            os.write(b);
            os.flush();
        } catch (Throwable ignored) {}
    }

    // ---------------------------------------------------------------- 路由

    private static JSONObject route(String method, String path, String query, String bodyText) throws Exception {
        JSONObject body = new JSONObject();
        if (bodyText != null && bodyText.trim().length() > 0) {
            try { body = new JSONObject(bodyText); } catch (Exception e) {
                JSONObject err = new JSONObject();
                err.put("ok", false);
                err.put("error", "请求体不是合法的 JSON");
                return err;
            }
        }
        if (path.equals("/") || path.equals("/ping")) {
            JSONObject r = new JSONObject();
            r.put("ok", true);
            r.put("plugin", "netpen");
            r.put("pluginVersion", VERSION);
            r.put("app", "NetPen 手机版");
            r.put("usage", "GET /status | POST /vpn {\"on\":true|false} | POST /rules {\"rules\":\"...\"} 或 {\"domain\":\"*.openai.com\",\"policy\":\"proxy|direct|block\"} | POST /app {\"package\":\"...\",\"policy\":\"proxy|direct|block|remove\"} | GET /remote/status | POST /remote/service {\"action\":\"start|stop|netfix|uninstall\"} | POST /remote/upstream {\"socks\":\"127.0.0.1:7897\"} | GET /remote/rules | POST /remote/rules {\"content\":\"...\"} | GET /remote/log?tail=100");
            return r;
        }
        if (path.equals("/status")) return buildStatus();

        if (path.equals("/vpn")) {
            if (!method.equals("POST")) return bad("请用 POST /vpn");
            if (!body.has("on")) return bad("缺少参数 on（true 打开分流 / false 关闭分流）");
            boolean on = body.optBoolean("on", false);
            boolean ok = setVpn(on);
            JSONObject r = buildStatus();
            r.put("ok", ok);
            if (!ok) {
                if (!r.has("error")) r.put("error", on ? "未能打开本机分流" : "未能关闭本机分流");
            }
            return r;
        }

        if (path.equals("/rules")) {
            if (!method.equals("POST")) return bad("请用 POST /rules");
            return updateRules(body);
        }

        if (path.equals("/app")) {
            if (!method.equals("POST")) return bad("请用 POST /app");
            return updateAppPolicy(body);
        }

        if (path.equals("/remote/status")) {
            if (!hasRemote()) return bad("尚未配对电脑：请先在「NetPen 手机版 → 远程管理」里配对电脑");
            String base = remoteBase();
            String token = Prefs.remoteToken(appCtx);
            JSONObject status = BridgeClient.get(base, "/api/status", token);
            JSONObject info = BridgeClient.get(base, "/api/mobile/info", token);
            JSONObject stats = BridgeClient.get(base, "/api/stats", token);
            if (info != null) { info.remove("relayPass"); info.remove("relayUser"); info.remove("token"); }
            JSONObject r = new JSONObject();
            boolean reachable = (status != null && status.optBoolean("ok", false)) || (info != null && info.optBoolean("ok", false));
            r.put("ok", reachable);
            if (!reachable) {
                r.put("error", "连不上电脑上的 NetPen：请确认电脑端桥接在运行、手机能访问 " + base + (info != null && info.has("error") ? "（" + info.optString("error") + "）" : ""));
            }
            r.put("computer", Prefs.remoteName(appCtx));
            r.put("base", base);
            r.put("status", status == null ? new JSONObject() : status);
            r.put("info", info == null ? new JSONObject() : info);
            r.put("stats", stats == null ? new JSONObject() : stats);
            return r;
        }

        if (path.equals("/remote/service")) {
            if (!method.equals("POST")) return bad("请用 POST /remote/service");
            if (!hasRemote()) return bad("尚未配对电脑：请先在「NetPen 手机版 → 远程管理」里配对电脑");
            String action = body.optString("action", "").trim().toLowerCase(Locale.US);
            if (!(action.equals("start") || action.equals("stop") || action.equals("netfix") || action.equals("uninstall"))) {
                return bad("action 只能是 start / stop / netfix / uninstall");
            }
            if (action.equals("uninstall") || action.equals("stop") || action.equals("netfix")) {
                if (!body.optBoolean("confirm", false)) {
                    JSONObject r = new JSONObject();
                    r.put("ok", false);
                    r.put("needConfirm", true);
                    r.put("error", "「" + action + "」会影响电脑上的 NetPen 服务，请先向用户确认，再带上 \"confirm\":true 重试");
                    return r;
                }
            }
            JSONObject r = BridgeClient.postJson(remoteBase(), "/api/service/" + action, Prefs.remoteToken(appCtx), new JSONObject());
            if (r == null) { r = new JSONObject(); r.put("ok", false); r.put("error", "电脑端没有返回结果"); }
            r.put("action", action);
            return r;
        }

        if (path.equals("/remote/upstream")) {
            if (!method.equals("POST")) return bad("请用 POST /remote/upstream");
            if (!hasRemote()) return bad("尚未配对电脑：请先在「NetPen 手机版 → 远程管理」里配对电脑");
            String base = remoteBase();
            String token = Prefs.remoteToken(appCtx);
            String socks = body.optString("socks", "").trim();
            String key = body.optString("key", "").trim();
            if (socks.isEmpty() && key.isEmpty()) return bad("请提供 socks（如 127.0.0.1:7897）或加速器 key");
            if (socks.isEmpty()) {
                JSONObject info = BridgeClient.get(base, "/api/mobile/info", token);
                JSONArray arr = info == null ? null : info.optJSONArray("accelerators");
                String matchedPort = "";
                String matchedName = "";
                if (arr != null) {
                    for (int i = 0; i < arr.length(); i++) {
                        JSONObject a = arr.optJSONObject(i);
                        if (a == null) continue;
                        boolean hit = key.equalsIgnoreCase(a.optString("key", "")) || key.equalsIgnoreCase(a.optString("name", ""));
                        if (hit) { matchedPort = String.valueOf(a.optInt("port", 0)); matchedName = a.optString("name", ""); break; }
                    }
                }
                if (matchedPort.isEmpty() || "0".equals(matchedPort)) {
                    return bad("电脑上没有找到加速器「" + key + "」，请先用 netpen_remote_status 查看可用的加速器列表");
                }
                socks = "127.0.0.1:" + matchedPort;
                JSONObject marker = new JSONObject();
                marker.put("accelerator", matchedName);
                JSONObject r = BridgeClient.postJson(base, "/api/mobile/upstream", token, putSocks(socks));
                if (r != null) r.put("accelerator", matchedName);
                r.put("socks", socks);
                return r;
            }
            JSONObject r = BridgeClient.postJson(base, "/api/mobile/upstream", token, putSocks(socks));
            if (r == null) r = new JSONObject();
            r.put("socks", socks);
            return r;
        }

        if (path.equals("/remote/rules")) {
            if (!hasRemote()) return bad("尚未配对电脑：请先在「NetPen 手机版 → 远程管理」里配对电脑");
            String base = remoteBase();
            String token = Prefs.remoteToken(appCtx);
            if (method.equals("GET")) {
                JSONObject cur = BridgeClient.get(base, "/api/rules", token);
                if (cur == null) cur = new JSONObject();
                cur.put("ok", cur.optBoolean("ok", false));
                return cur;
            }
            if (!method.equals("POST")) return bad("请用 GET /remote/rules 或 POST /remote/rules");
            if (!body.has("content")) return bad("缺少参数 content（电脑上整份规则文件内容）");
            String content = body.optString("content", "");
            JSONObject cur = BridgeClient.get(base, "/api/rules", token);
            if (cur == null || !cur.optBoolean("ok", false)) {
                JSONObject r = new JSONObject();
                r.put("ok", false);
                r.put("error", cur == null ? "读取电脑当前规则失败" : cur.optString("error", "读取电脑当前规则失败"));
                return r;
            }
            JSONObject r = BridgeClient.postRaw(base, "/api/rules", token, content, cur.optString("revision", ""));
            if (r == null) r = new JSONObject();
            if (!r.has("ok") && r.has("saved")) r.put("ok", r.optBoolean("saved", false));
            return r;
        }

        if (path.equals("/remote/log")) {
            if (!hasRemote()) return bad("尚未配对电脑：请先在「NetPen 手机版 → 远程管理」里配对电脑");
            int tail = 100;
            try {
                for (String kv : query.split("&")) {
                    String[] p = kv.split("=");
                    if (p.length == 2 && p[0].equals("tail")) tail = Integer.parseInt(p[1]);
                }
            } catch (Exception ignored) {}
            if (tail < 1) tail = 1;
            if (tail > 500) tail = 500;
            JSONObject r = BridgeClient.get(remoteBase(), "/api/log?tail=" + tail, Prefs.remoteToken(appCtx));
            if (r == null) r = new JSONObject();
            return r;
        }

        JSONObject r = new JSONObject();
        r.put("ok", false);
        r.put("status", 404);
        r.put("error", "未知的插件接口：" + method + " " + path + "（可用接口见 GET /）");
        return r;
    }

    private static JSONObject putSocks(String socks) throws Exception {
        JSONObject b = new JSONObject();
        b.put("socks", socks);
        return b;
    }

    private static JSONObject bad(String msg) throws Exception {
        JSONObject r = new JSONObject();
        r.put("ok", false);
        r.put("error", msg);
        return r;
    }

    private static boolean hasRemote() {
        String h = Prefs.remoteHost(appCtx);
        return h != null && !h.isEmpty();
    }

    private static String remoteBase() {
        return Prefs.remoteHost(appCtx) + ":" + Prefs.remotePort(appCtx);
    }

    // ---------------------------------------------------------------- 状态

    private static String policyName(int p) {
        if (p == RuleEngine.DIRECT) return "direct";
        if (p == RuleEngine.BLOCK) return "block";
        return "proxy";
    }

    private static JSONObject buildStatus() throws Exception {
        Context c = appCtx;
        JSONObject r = new JSONObject();
        r.put("ok", true);
        r.put("plugin", "netpen");
        r.put("pluginVersion", VERSION);
        r.put("vpnRunning", NetPenVpnService.running);
        r.put("lastError", NetPenVpnService.lastError == null ? "" : NetPenVpnService.lastError);
        r.put("pluginPort", PORT);

        String mode = Prefs.upstreamMode(c);
        r.put("upstreamMode", mode);
        JSONObject auto = new JSONObject();
        boolean paired = Prefs.autoHost(c) != null && !Prefs.autoHost(c).isEmpty();
        auto.put("paired", paired);
        auto.put("computer", Prefs.autoName(c));
        auto.put("host", Prefs.autoHost(c));
        auto.put("httpPort", Prefs.autoHttpPort(c));
        auto.put("relayPort", Prefs.autoRelayPort(c));
        auto.put("upstream", Prefs.autoUpstream(c));
        auto.put("publicHost", Prefs.autoPublicHost(c));
        auto.put("lanHost", Prefs.autoLanHost(c));
        auto.put("relayAuth", Prefs.autoRelayUser(c) != null && !Prefs.autoRelayUser(c).isEmpty());
        r.put("auto", auto);
        JSONObject manual = new JSONObject();
        manual.put("configured", Prefs.manualHost(c) != null && !Prefs.manualHost(c).isEmpty());
        manual.put("host", Prefs.manualHost(c));
        manual.put("port", Prefs.manualPort(c));
        r.put("manual", manual);

        JSONArray apps = new JSONArray();
        LinkedHashMap<String, Integer> map = Prefs.appPolicies(c);
        for (Map.Entry<String, Integer> e : map.entrySet()) {
            JSONObject a = new JSONObject();
            a.put("package", e.getKey());
            a.put("policy", policyName(e.getValue()));
            a.put("label", appLabel(c, e.getKey()));
            apps.put(a);
        }
        r.put("tunnelApps", apps);
        r.put("rules", Prefs.domainRules(c));

        Stats s = NetPenVpnService.stats;
        if (s == null) s = new Stats();
        JSONObject st = new JSONObject();
        st.put("upstream", s.upstream == null ? "" : s.upstream);
        st.put("activeConns", s.activeConns.get());
        st.put("proxyConns", s.proxyConns.get());
        st.put("directConns", s.directConns.get());
        st.put("blockedConns", s.blockedConns.get());
        st.put("dnsQueries", s.dnsQueries.get());
        st.put("upBytes", s.upBytes.get());
        st.put("downBytes", s.downBytes.get());
        st.put("lastDomain", s.lastDomain == null ? "" : s.lastDomain);
        st.put("lastError", s.lastError == null ? "" : s.lastError);
        r.put("stats", st);

        JSONObject remote = new JSONObject();
        remote.put("paired", hasRemote());
        remote.put("name", Prefs.remoteName(c));
        remote.put("base", hasRemote() ? remoteBase() : "");
        r.put("remote", remote);
        return r;
    }

    private static String appLabel(Context c, String pkg) {
        try {
            CharSequence cs = c.getPackageManager().getApplicationLabel(c.getPackageManager().getApplicationInfo(pkg, 0));
            return cs == null ? "" : cs.toString();
        } catch (Exception e) {
            return "";
        }
    }

    // ---------------------------------------------------------------- 动作

    /** 打开/关闭本机分流；等待状态变化后返回是否成功。 */
    private static boolean setVpn(boolean on) {
        Context c = appCtx;
        if (on) {
            if (NetPenVpnService.running) {
                NetPenVpnService.lastError = "";
                return true;
            }
            if (Prefs.tunnelPackages(c).isEmpty()) {
                NetPenVpnService.lastError = "请先设置至少一个接管的应用（可用 netpen_app 添加）";
                return false;
            }
            try {
                if (VpnService.prepare(c) != null) {
                    NetPenVpnService.lastError = "系统尚未授予 VPN 权限：请先打开一次 NetPen 手机版 App，在首页打开分流开关并点「确定」授权，之后智能体就能直接开关分流";
                    return false;
                }
            } catch (Throwable t) {
                android.util.Log.w(TAG, "plugin vpn prepare err: " + t);
            }
            NetPenVpnService.lastError = "";
            Intent i = new Intent(c, NetPenVpnService.class);
            i.setAction(NetPenVpnService.ACTION_START);
            try {
                if (android.os.Build.VERSION.SDK_INT >= 26) c.startForegroundService(i); else c.startService(i);
            } catch (Throwable t) {
                String msg = String.valueOf(t);
                if (msg.contains("ForegroundServiceStartNotAllowed") || msg.contains("BackgroundServiceStartNotAllowed") || msg.contains("Background")) {
                    NetPenVpnService.lastError = "系统不允许后台启动分流：请先打开 NetPen 手机版 App（保持在前台几秒）再打开分流";
                } else {
                    NetPenVpnService.lastError = "启动分流失败：" + t;
                }
                return false;
            }
            long deadline = System.currentTimeMillis() + 6000;
            while (System.currentTimeMillis() < deadline) {
                if (NetPenVpnService.running) return true;
                String le = NetPenVpnService.lastError;
                if (le != null && le.length() > 0) return false;
                sleep(120);
            }
            NetPenVpnService.lastError = NetPenVpnService.lastError == null || NetPenVpnService.lastError.isEmpty()
                    ? "分流启动超时（6 秒内未就绪）" : NetPenVpnService.lastError;
            return false;
        } else {
            if (!NetPenVpnService.running) return true;
            Intent i = new Intent(c, NetPenVpnService.class);
            i.setAction(NetPenVpnService.ACTION_STOP);
            try { c.startService(i); } catch (Throwable t) {
                android.util.Log.w(TAG, "plugin vpn stop via service failed: " + t);
            }
            long deadline = System.currentTimeMillis() + 3000;
            while (System.currentTimeMillis() < deadline) {
                if (!NetPenVpnService.running) return true;
                sleep(100);
            }
            return !NetPenVpnService.running;
        }
    }

    private static JSONObject updateRules(JSONObject body) throws Exception {
        Context c = appCtx;
        String cur = Prefs.domainRules(c);
        String next;
        String mode;
        if (body.has("rules")) {
            String rules = body.optString("rules", "");
            next = rules.replace("\r\n", "\n").replace("\r", "\n");
            mode = "replace";
        } else if (body.has("domain")) {
            String domain = body.optString("domain", "").trim().toLowerCase(Locale.US);
            String policy = body.optString("policy", "proxy").trim().toLowerCase(Locale.US);
            if (domain.isEmpty() || domain.contains(" ") || domain.contains("\t") || domain.contains("\n")) {
                return bad("domain 不合法（示例：*.openai.com 或 example.com 或 *）");
            }
            if (RuleEngine.parseAction(policy) == 0) return bad("policy 只能是 proxy / direct / block");
            policy = policyName(RuleEngine.parseAction(policy));
            List<String> out = new ArrayList<String>();
            boolean replaced = false;
            for (String raw : cur.replace("\r", "").split("\n")) {
                String line = raw.trim();
                if (!line.isEmpty() && !line.startsWith("#")) {
                    String[] parts = line.split("\\s+");
                    if (parts.length >= 1 && parts[0].toLowerCase(Locale.US).equals(domain)) {
                        if (!replaced) {
                            out.add(domain + " " + policy);
                            replaced = true;
                        }
                        continue;
                    }
                }
                out.add(raw);
            }
            if (!replaced) out.add(domain + " " + policy);
            StringBuilder sb = new StringBuilder();
            for (int i = 0; i < out.size(); i++) {
                if (i > 0) sb.append("\n");
                sb.append(out.get(i));
            }
            next = sb.toString();
            mode = "upsert";
        } else {
            return bad("请提供 rules（整段规则文本）或 domain + policy（添加/修改一条域名规则，policy 为 proxy / direct / block）");
        }
        Prefs.setDomainRules(c, next);
        JSONObject r = new JSONObject();
        boolean restarted = restartVpnIfRunning();
        r.put("ok", true);
        r.put("mode", mode);
        r.put("rules", next);
        r.put("vpnRunning", NetPenVpnService.running);
        r.put("restarted", restarted);
        if (restarted) r.put("note", "规则已生效（分流已自动重启）");
        else if (!NetPenVpnService.running) r.put("note", "规则已保存，下次打开分流时生效");
        else r.put("note", "规则已保存，但分流重启未成功，请检查分流状态");
        return r;
    }

    private static JSONObject updateAppPolicy(JSONObject body) throws Exception {
        Context c = appCtx;
        String pkg = body.optString("package", "").trim();
        String policy = body.optString("policy", "proxy").trim().toLowerCase(Locale.US);
        if (pkg.isEmpty()) return bad("缺少参数 package（应用包名，如 com.tencent.mm）");
        LinkedHashMap<String, Integer> map = Prefs.appPolicies(c);
        boolean removed = false;
        if (policy.equals("remove") || policy.equals("delete") || policy.equals("off")) {
            removed = map.remove(pkg) != null;
        } else {
            int act = RuleEngine.parseAction(policy);
            if (act == 0) return bad("policy 只能是 proxy / direct / block / remove");
            try {
                c.getPackageManager().getPackageInfo(pkg, 0);
            } catch (Exception e) {
                return bad("手机上没有安装应用：" + pkg + "（包名要完整，如 com.tencent.mm）");
            }
            map.put(pkg, act);
        }
        Prefs.saveAppPolicies(c, map);
        JSONObject r = new JSONObject();
        r.put("ok", true);
        r.put("package", pkg);
        r.put("label", appLabel(c, pkg));
        r.put("policy", removed ? "removed" : policyName(RuleEngine.parseAction(policy)));
        JSONObject st = buildStatus();
        r.put("vpnRunning", st.optBoolean("vpnRunning", false));
        r.put("tunnelApps", st.optJSONArray("tunnelApps"));
        boolean restarted = restartVpnIfRunning();
        r.put("restarted", restarted);
        if (NetPenVpnService.running) r.put("note", "接管应用已更新并重启分流生效");
        else if (NetPenVpnService.lastError != null && NetPenVpnService.lastError.length() > 0) r.put("note", "接管应用已更新；重启分流失败：" + NetPenVpnService.lastError);
        else r.put("note", "接管应用已更新，下次打开分流时生效");
        return r;
    }

    /** 规则 / 接管应用变化后需重建 TUN 才生效：分流运行中则自动关→开。 */
    private static boolean restartVpnIfRunning() {
        if (!NetPenVpnService.running) return false;
        setVpn(false);
        try { Thread.sleep(900); } catch (Exception ignored) {}
        return setVpn(true);
    }

    private static void sleep(long ms) {
        try { Thread.sleep(ms); } catch (Exception ignored) {}
    }
}