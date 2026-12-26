package com.netpen.mobile;

import java.net.InetAddress;
import java.net.UnknownHostException;
import java.nio.charset.StandardCharsets;
import java.util.Locale;
import java.util.concurrent.atomic.AtomicInteger;

/** 字节/网络/嗅探小工具（纯 Java）。 */
public final class Util {
    private Util() {}

    static final int FLAG_FIN = 0x01;
    static final int FLAG_SYN = 0x02;
    static final int FLAG_RST = 0x04;
    static final int FLAG_PSH = 0x08;
    static final int FLAG_ACK = 0x10;

    private static final AtomicInteger IP_ID = new AtomicInteger(1);

    public static int u16(byte[] b, int off) {
        return ((b[off] & 0xFF) << 8) | (b[off + 1] & 0xFF);
    }

    public static long u32(byte[] b, int off) {
        return ((long) (b[off] & 0xFF) << 24) | ((long) (b[off + 1] & 0xFF) << 16)
                | ((long) (b[off + 2] & 0xFF) << 8) | (b[off + 3] & 0xFF);
    }

    public static int i32(byte[] b, int off) {
        return ((b[off] & 0xFF) << 24) | ((b[off + 1] & 0xFF) << 16)
                | ((b[off + 2] & 0xFF) << 8) | (b[off + 3] & 0xFF);
    }

    public static void putInt(byte[] b, int off, int v) {
        b[off] = (byte) (v >>> 24);
        b[off + 1] = (byte) (v >>> 16);
        b[off + 2] = (byte) (v >>> 8);
        b[off + 3] = (byte) v;
    }

    public static void putShort(byte[] b, int off, int v) {
        b[off] = (byte) (v >>> 8);
        b[off + 1] = (byte) v;
    }

    public static InetAddress intToInet(int ip) {
        byte[] a = new byte[]{(byte) (ip >>> 24), (byte) (ip >>> 16), (byte) (ip >>> 8), (byte) ip};
        try {
            return InetAddress.getByAddress(a);
        } catch (UnknownHostException e) {
            throw new RuntimeException(e);
        }
    }

    public static String intToIp(int ip) {
        return ((ip >>> 24) & 0xFF) + "." + ((ip >>> 16) & 0xFF) + "." + ((ip >>> 8) & 0xFF) + "." + (ip & 0xFF);
    }

    /** 局域网/本机/保留地址：直连，不走代理。 */
    public static boolean isLocalOrPrivateIp(int ip) {
        int a = (ip >>> 24) & 0xFF;
        int b = (ip >>> 16) & 0xFF;
        if (a == 10) return true;
        if (a == 127) return true;
        if (a == 192 && b == 168) return true;
        if (a == 172 && b >= 16 && b <= 31) return true;
        if (a == 169 && b == 254) return true;
        if (a == 100 && b >= 64 && b <= 127) return true;
        if (a == 0) return true;
        if (a >= 224) return true;
        return false;
    }

    /** 主机字符串是否属于局域网/私有地址（localhost、10/8、172.16/12、192.168/16、169.254/16、100.64/10 等）；域名与公网 IP 返回 false。 */
    public static boolean isPrivateHost(String host) {
        if (host == null) return false;
        String s = host.trim();
        if (s.isEmpty()) return false;
        if (s.equalsIgnoreCase("localhost")) return true;
        String[] p = s.split("\\.");
        if (p.length != 4) return false;
        int ip = 0;
        try {
            for (int i = 0; i < 4; i++) {
                int v = Integer.parseInt(p[i]);
                if (v < 0 || v > 255) return false;
                ip = (ip << 8) | v;
            }
        } catch (Exception e) {
            return false;
        }
        return isLocalOrPrivateIp(ip);
    }

    public static boolean isIpLiteral(String s) {
        if (s == null || s.isEmpty()) return false;
        for (int i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            if (!(c == '.' || c == ':' || (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) return false;
        }
        return s.indexOf('.') > 0 || s.indexOf(':') > 0;
    }

    public static int checksum(byte[] data, int off, int len, int sum) {
        int n = len;
        int i = off;
        while (n > 1) {
            sum += ((data[i] & 0xFF) << 8) | (data[i + 1] & 0xFF);
            i += 2;
            n -= 2;
        }
        if (n == 1) sum += (data[i] & 0xFF) << 8;
        while ((sum >> 16) != 0) sum = (sum & 0xFFFF) + (sum >> 16);
        return (~sum) & 0xFFFF;
    }

    public static byte[] buildTcpPacket(int srcIp, int dstIp, int srcPort, int dstPort,
                                        long seq, long ack, int flags, byte[] payload, int pOff, int pLen) {
        byte[] p = new byte[40 + pLen];
        p[0] = 0x45;
        p[1] = 0;
        putShort(p, 2, 40 + pLen);
        putShort(p, 4, IP_ID.getAndIncrement() & 0xFFFF);
        putShort(p, 6, 0x4000);
        p[8] = 64;
        p[9] = 6;
        putInt(p, 12, srcIp);
        putInt(p, 16, dstIp);
        putShort(p, 10, checksum(p, 0, 20, 0));

        putShort(p, 20, srcPort);
        putShort(p, 22, dstPort);
        putInt(p, 24, (int) seq);
        putInt(p, 28, (int) ack);
        p[32] = 0x50;
        p[33] = (byte) flags;
        putShort(p, 34, 65535);
        putShort(p, 36, 0);
        putShort(p, 38, 0);
        if (pLen > 0 && payload != null) System.arraycopy(payload, pOff, p, 40, pLen);

        int sum = ((srcIp >>> 16) & 0xFFFF) + (srcIp & 0xFFFF)
                + ((dstIp >>> 16) & 0xFFFF) + (dstIp & 0xFFFF)
                + 6 + (20 + pLen);
        int tcpSum = checksum(p, 20, 20 + pLen, sum);
        putShort(p, 36, tcpSum);
        return p;
    }

    public static byte[] buildUdpPacket(int srcIp, int dstIp, int srcPort, int dstPort, byte[] payload, int pOff, int pLen) {
        byte[] p = new byte[28 + pLen];
        p[0] = 0x45;
        p[1] = 0;
        putShort(p, 2, 28 + pLen);
        putShort(p, 4, IP_ID.getAndIncrement() & 0xFFFF);
        putShort(p, 6, 0x4000);
        p[8] = 64;
        p[9] = 17;
        putInt(p, 12, srcIp);
        putInt(p, 16, dstIp);
        putShort(p, 10, checksum(p, 0, 20, 0));

        putShort(p, 20, srcPort);
        putShort(p, 22, dstPort);
        putShort(p, 24, 8 + pLen);
        putShort(p, 26, 0); // IPv4 UDP 校验和 0 表示不校验
        if (pLen > 0 && payload != null) System.arraycopy(payload, pOff, p, 28, pLen);
        return p;
    }

    // ---------------- 域名嗅探（TLS SNI / HTTP Host） ----------------
    private static final String[] HTTP_METHODS = {"GET ", "POST ", "HEAD ", "PUT ", "CONNECT ", "OPTIONS ", "DELETE ", "PATCH "};

    /**
     * 返回 null：数据不足，需要继续等待；
     * 返回 ""：无法识别域名，使用默认策略；
     * 返回域名：识别成功。
     */
    public static String sniffDomain(byte[] data, int len) {
        if (len <= 0) return null;
        int b0 = data[0] & 0xFF;
        if (b0 == 0x16) {
            if (len < 5) return null;
            int recType = data[5] & 0xFF;
            if (len >= 6 && recType != 0x01) return "";
            int recLen = ((data[3] & 0xFF) << 8) | (data[4] & 0xFF);
            if (recLen < 4 || recLen > 18432) return "";
            if (len < 5 + recLen) return len > 16000 ? "" : null;
            String s = parseClientHelloSni(data, 5, 5 + recLen);
            return s == null ? "" : s;
        }
        // 判断是否 HTTP 请求开头
        boolean maybeHttp = false;
        for (String m : HTTP_METHODS) {
            int cmp = Math.min(len, m.length());
            boolean prefix = true;
            for (int i = 0; i < cmp; i++) {
                if ((data[i] & 0xFF) != m.charAt(i)) { prefix = false; break; }
            }
            if (prefix) {
                if (len < m.length()) { maybeHttp = true; } else { maybeHttp = true; break; }
            }
        }
        if (!maybeHttp) return "";
        int end = indexOfHeaderEnd(data, len);
        if (end < 0) return len > 8000 ? "" : null;
        String head = new String(data, 0, end, StandardCharsets.ISO_8859_1);
        String[] lines = head.split("\r\n");
        for (String line : lines) {
            int c = line.indexOf(':');
            if (c > 0 && line.substring(0, c).trim().equalsIgnoreCase("host")) {
                String h = line.substring(c + 1).trim().toLowerCase(Locale.US);
                int colon = h.indexOf(':');
                if (colon > 0) h = h.substring(0, colon);
                return h;
            }
        }
        return "";
    }

    private static int indexOfHeaderEnd(byte[] d, int len) {
        for (int i = 0; i + 3 < len; i++) {
            if (d[i] == '\r' && d[i + 1] == '\n' && d[i + 2] == '\r' && d[i + 3] == '\n') return i;
        }
        return -1;
    }

    private static String parseClientHelloSni(byte[] d, int start, int end) {
        try {
            int p = start;
            if ((d[p] & 0xFF) != 0x01) return null; // handshake: ClientHello
            p += 4; // type + 3 字节长度
            p += 2 + 32; // version + random
            int sidLen = d[p] & 0xFF; p += 1 + sidLen;
            int csLen = u16(d, p); p += 2 + csLen;
            int compLen = d[p] & 0xFF; p += 1 + compLen;
            if (p + 2 > end) return null;
            int extTotal = u16(d, p); p += 2;
            int extEnd = Math.min(end, p + extTotal);
            while (p + 4 <= extEnd) {
                int extType = u16(d, p);
                int extLen = u16(d, p + 2);
                p += 4;
                if (extType == 0x0000) {
                    int listLen = u16(d, p);
                    int np = p + 2;
                    int npEnd = Math.min(extEnd, p + 2 + listLen);
                    while (np + 3 <= npEnd) {
                        int nameType = d[np] & 0xFF;
                        int nameLen = u16(d, np + 1);
                        np += 3;
                        if (nameType == 0) {
                            if (np + nameLen > d.length) return null;
                            return new String(d, np, nameLen, StandardCharsets.US_ASCII).toLowerCase(Locale.US);
                        }
                        np += nameLen;
                    }
                    return null;
                }
                p += extLen;
            }
            return null;
        } catch (Exception e) {
            return null;
        }
    }

    public static String fmtBytes(long n) {
        if (n < 1024) return n + " B";
        double v = n;
        String[] units = {"B", "KB", "MB", "GB", "TB"};
        int i = 0;
        while (v >= 1024 && i < units.length - 1) { v /= 1024; i++; }
        return String.format(Locale.US, i == 0 ? "%.0f %s" : "%.1f %s", v, units[i]);
    }
}