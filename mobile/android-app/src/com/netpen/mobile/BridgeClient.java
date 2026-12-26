package com.netpen.mobile;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.ByteArrayOutputStream;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.DatagramPacket;
import java.net.DatagramSocket;
import java.net.HttpURLConnection;
import java.net.InetAddress;
import java.net.SocketTimeoutException;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;

/** 与电脑端 NetPenMobileBridge 通信：局域网发现 + HTTP 远程管理接口。 */
public class BridgeClient {
    public static final int DISCOVERY_PORT = 8790;

    public static class Discovered {
        public String host;
        public int httpPort;
        public int relayPort;
        public String name;
        public String version;
        public boolean paired;
        public String token;
    }

    /** 广播扫描局域网中运行着 NetPen 手机桥接的电脑。 */
    public static List<Discovered> discover(int timeoutMs) {
        List<Discovered> list = new ArrayList<>();
        DatagramSocket ds = null;
        try {
            ds = new DatagramSocket();
            ds.setBroadcast(true);
            ds.setSoTimeout(350);
            byte[] msg = "NETPEN_MOBILE_DISCOVER".getBytes(StandardCharsets.US_ASCII);
            InetAddress bcast = InetAddress.getByName("255.255.255.255");
            long end = System.currentTimeMillis() + timeoutMs;
            long lastSend = 0;
            byte[] buf = new byte[2048];
            while (System.currentTimeMillis() < end) {
                long now = System.currentTimeMillis();
                if (now - lastSend > 600) {
                    lastSend = now;
                    try {
                        ds.send(new DatagramPacket(msg, msg.length, bcast, DISCOVERY_PORT));
                    } catch (Exception ignored) {}
                }
                try {
                    DatagramPacket p = new DatagramPacket(buf, buf.length);
                    ds.receive(p);
                    String s = new String(p.getData(), 0, p.getLength(), StandardCharsets.UTF_8);
                    JSONObject o = new JSONObject(s);
                    if (!"mobile".equals(o.optString("netpen"))) continue;
                    Discovered d = new Discovered();
                    d.host = p.getAddress().getHostAddress();
                    d.httpPort = o.optInt("httpPort", 8788);
                    d.relayPort = o.optInt("relayPort", 8789);
                    d.name = o.optString("name", d.host);
                    d.version = o.optString("version", "");
                    boolean dup = false;
                    for (Discovered x : list) {
                        if (x.host.equals(d.host) && x.httpPort == d.httpPort) { dup = true; break; }
                    }
                    if (!dup) list.add(d);
                } catch (SocketTimeoutException ignored) {
                } catch (Exception ignored) {}
            }
        } catch (Exception ignored) {
        } finally {
            if (ds != null) try { ds.close(); } catch (Exception ignored) {}
        }
        return list;
    }

    public static JSONObject get(String base, String path, String token) {
        return request("GET", base, path, token, null, null, 8000);
    }

    public static JSONObject postJson(String base, String path, String token, JSONObject body) {
        return request("POST", base, path, token, body == null ? "{}" : body.toString(), null, 90000);
    }

    public static JSONObject postRaw(String base, String path, String token, String raw, String revision) {
        return requestRaw("POST", base, path, token, raw, revision, 25000);
    }

    public static JSONObject pair(String base, String code) {
        JSONObject b = new JSONObject();
        try { b.put("code", code); } catch (Exception ignored) {}
        return request("POST", base, "/api/mobile/pair", "", b.toString(), null, 8000);
    }

    private static JSONObject request(String method, String base, String path, String token,
                                      String jsonBody, String revision, int timeoutMs) {
        return requestInner(method, base, path, token, jsonBody, "application/json; charset=utf-8", revision, timeoutMs);
    }

    private static JSONObject requestRaw(String method, String base, String path, String token,
                                         String rawBody, String revision, int timeoutMs) {
        return requestInner(method, base, path, token, rawBody, "text/plain; charset=utf-8", revision, timeoutMs);
    }

    private static JSONObject requestInner(String method, String base, String path, String token,
                                           String body, String contentType, String revision, int timeoutMs) {
        HttpURLConnection conn = null;
        JSONObject fail = new JSONObject();
        try {
            URL url = new URL("http://" + base + path);
            conn = (HttpURLConnection) url.openConnection();
            conn.setRequestMethod(method);
            conn.setConnectTimeout(4000);
            conn.setReadTimeout(timeoutMs);
            conn.setUseCaches(false);
            if (token != null && !token.isEmpty()) conn.setRequestProperty("X-NetPen-Token", token);
            if (revision != null) conn.setRequestProperty("X-NetPen-Revision", revision);
            if (body != null) {
                conn.setDoOutput(true);
                conn.setRequestProperty("Content-Type", contentType);
                byte[] bb = body.getBytes(StandardCharsets.UTF_8);
                conn.setFixedLengthStreamingMode(bb.length);
                OutputStream os = conn.getOutputStream();
                os.write(bb);
                os.close();
            }
            int code = conn.getResponseCode();
            InputStream is = code >= 400 ? conn.getErrorStream() : conn.getInputStream();
            String text = is == null ? "" : readAll(is);
            JSONObject o;
            try {
                o = new JSONObject(text);
            } catch (Exception e) {
                o = new JSONObject();
                o.put("ok", false);
                o.put("error", "电脑返回内容无法解析" + (text.isEmpty() ? "" : "：" + text.substring(0, Math.min(80, text.length()))));
            }
            if (code >= 400 && o.optBoolean("ok", false)) {
                o.put("ok", false);
            }
            return o;
        } catch (Exception e) {
            try {
                fail.put("ok", false);
                fail.put("error", "连接电脑失败：" + e.getClass().getSimpleName() + (e.getMessage() == null ? "" : " " + e.getMessage()));
            } catch (Exception ignored) {}
            return fail;
        } finally {
            if (conn != null) conn.disconnect();
        }
    }

    private static String readAll(InputStream is) throws Exception {
        try {
            ByteArrayOutputStream bos = new ByteArrayOutputStream();
            byte[] buf = new byte[8192];
            int n;
            while ((n = is.read(buf)) > 0) bos.write(buf, 0, n);
            return new String(bos.toByteArray(), StandardCharsets.UTF_8);
        } finally {
            is.close();
        }
    }
}