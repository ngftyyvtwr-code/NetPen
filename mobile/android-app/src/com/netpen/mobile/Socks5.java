package com.netpen.mobile;

import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.InetSocketAddress;
import java.net.Socket;
import java.nio.charset.StandardCharsets;

/** 最小 SOCKS5 客户端（RFC1928 CONNECT + RFC1929 用户名密码）。 */
public final class Socks5 {
    private Socks5() {}

    public interface SocketFactory {
        /** 创建并 protect 一个普通 Socket（不连接）。 */
        Socket newProtectedSocket() throws IOException;
    }

    public static Socket connect(String proxyHost, int proxyPort, String user, String pass,
                                 String destHost, int destPort, int timeoutMs, SocketFactory sf) throws IOException {
        Socket s = sf.newProtectedSocket();
        boolean ok = false;
        try {
            s.connect(new InetSocketAddress(proxyHost, proxyPort), timeoutMs);
            s.setSoTimeout(12000);
            s.setTcpNoDelay(true);
            InputStream in = s.getInputStream();
            OutputStream out = s.getOutputStream();

            boolean hasAuth = user != null && user.length() > 0;
            if (hasAuth) {
                out.write(new byte[]{0x05, 0x02, 0x00, 0x02});
            } else {
                out.write(new byte[]{0x05, 0x01, 0x00});
            }
            out.flush();
            byte[] hdr = readN(in, 2);
            if (hdr[0] != 0x05) throw new IOException("SOCKS5 版本错误");
            int method = hdr[1] & 0xFF;
            if (method == 0x02) {
                if (!hasAuth) throw new IOException("代理需要用户名密码");
                byte[] u = user.getBytes(StandardCharsets.UTF_8);
                byte[] p = pass == null ? new byte[0] : pass.getBytes(StandardCharsets.UTF_8);
                byte[] auth = new byte[3 + u.length + p.length];
                auth[0] = 0x01;
                auth[1] = (byte) u.length;
                System.arraycopy(u, 0, auth, 2, u.length);
                auth[2 + u.length] = (byte) p.length;
                System.arraycopy(p, 0, auth, 3 + u.length, p.length);
                out.write(auth);
                out.flush();
                byte[] ar = readN(in, 2);
                if (ar[1] != 0x00) throw new IOException("SOCKS5 认证失败");
            } else if (method == 0xFF) {
                throw new IOException("SOCKS5 代理拒绝了认证方式（电脑中继可能已开启账号密码认证，请重新配对以自动获取，或检查手动填写的账号密码）");
            } else if (method != 0x00) {
                throw new IOException("代理不接受认证方式: " + method);
            }

            byte[] req;
            boolean ipv4 = false;
            boolean ipv6 = false;
            byte[] ipBytes = null;
            String host = destHost == null ? "" : destHost.trim();
            if (Util.isIpLiteral(host)) {
                try {
                    java.net.InetAddress a = java.net.InetAddress.getByName(host);
                    ipBytes = a.getAddress();
                    ipv4 = ipBytes.length == 4;
                    ipv6 = ipBytes.length == 16;
                } catch (Exception ignored) {}
            }
            if (ipv4 || ipv6) {
                req = new byte[4 + ipBytes.length + 2];
                req[0] = 0x05; req[1] = 0x01; req[2] = 0x00;
                req[3] = (byte) (ipv4 ? 0x01 : 0x04);
                System.arraycopy(ipBytes, 0, req, 4, ipBytes.length);
                req[req.length - 2] = (byte) (destPort >> 8);
                req[req.length - 1] = (byte) destPort;
            } else {
                byte[] h = host.getBytes(StandardCharsets.UTF_8);
                if (h.length > 255) throw new IOException("域名过长");
                req = new byte[4 + 1 + h.length + 2];
                req[0] = 0x05; req[1] = 0x01; req[2] = 0x00; req[3] = 0x03;
                req[4] = (byte) h.length;
                System.arraycopy(h, 0, req, 5, h.length);
                req[req.length - 2] = (byte) (destPort >> 8);
                req[req.length - 1] = (byte) destPort;
            }
            out.write(req);
            out.flush();

            byte[] rep = readN(in, 4);
            if (rep[0] != 0x05) throw new IOException("SOCKS5 应答错误");
            if (rep[1] != 0x00) throw new IOException("SOCKS5 连接被拒绝或失败 (" + (rep[1] & 0xFF) + ")");
            int atyp = rep[3] & 0xFF;
            int skip;
            if (atyp == 0x01) skip = 4 + 2;
            else if (atyp == 0x04) skip = 16 + 2;
            else if (atyp == 0x03) { byte[] l = readN(in, 1); skip = (l[0] & 0xFF) + 2; }
            else throw new IOException("SOCKS5 地址类型错误");
            readN(in, skip);
            s.setSoTimeout(0);
            ok = true;
            return s;
        } finally {
            if (!ok) {
                try { s.close(); } catch (Exception ignored) {}
            }
        }
    }

    private static byte[] readN(InputStream in, int n) throws IOException {
        byte[] b = new byte[n];
        int off = 0;
        while (off < n) {
            int r = in.read(b, off, n - off);
            if (r < 0) throw new IOException("连接已断开");
            off += r;
        }
        return b;
    }
}