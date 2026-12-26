package com.netpen.mobile;

import java.io.ByteArrayOutputStream;
import java.io.FileDescriptor;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.DatagramPacket;
import java.net.DatagramSocket;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.net.Socket;
import java.nio.ByteBuffer;
import java.nio.channels.DatagramChannel;
import java.util.Arrays;
import java.util.Iterator;
import java.util.Map;
import java.util.concurrent.ConcurrentHashMap;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;
import java.util.concurrent.LinkedBlockingQueue;
import java.util.concurrent.ScheduledExecutorService;
import java.util.concurrent.ScheduledFuture;
import java.util.concurrent.ThreadLocalRandom;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.atomic.AtomicInteger;

/**
 * 用户态 tun2socks：从 VpnService 的 TUN 读取 IP 包，
 * TCP 通过 SOCKS5（或直连）转发，UDP 53 转为 DNS 查询（代理走 TCP DNS，直连走 UDP），
 * 其余 UDP 仅在直连策略下做简单 NAT，代理/禁止策略下丢弃。
 */
public class Tun2Socks {
    public interface Protector {
        Socket newProtectedSocket() throws IOException;
        boolean protect(DatagramSocket s);
    }

    public interface PolicyProvider {
        /** @return RuleEngine.PROXY / DIRECT / BLOCK */
        int policyFor(int protocol, int srcPort, int dstIp, int dstPort);
    }

    public static class Config {
        public String proxyHost = "";
        public int proxyPort = 0;
        public String proxyUser = "";
        public String proxyPass = "";
        public RuleEngine rules = new RuleEngine();
    }

    private static final int STATE_SYN_RCVD = 0;
    private static final int STATE_CONNECTING = 1;
    private static final int STATE_ESTABLISHED = 2;
    private static final int STATE_CLOSED = 3;
    private static final byte[] SENTINEL = new byte[0];

    private final FileDescriptor tunFd;
    private final Protector protector;
    private final PolicyProvider policyProvider;
    private final Config cfg;
    private final Stats stats;
    private final FileInputStream in;
    private final FileOutputStream out;
    private final Object writeLock = new Object();
    private final Object statsLock = new Object();
    private volatile boolean running = true;

    private final ConcurrentHashMap<Long, TcpFlow> flows = new ConcurrentHashMap<>();
    private final ConcurrentHashMap<Long, UdpSession> udpSessions = new ConcurrentHashMap<>();
    private final ExecutorService pool = Executors.newCachedThreadPool();
    private final ScheduledExecutorService scheduler = Executors.newSingleThreadScheduledExecutor();

    public Tun2Socks(FileDescriptor tunFd, Protector protector, PolicyProvider policyProvider, Config cfg, Stats stats) {
        this.tunFd = tunFd;
        this.protector = protector;
        this.policyProvider = policyProvider;
        this.cfg = cfg;
        this.stats = stats;
        this.in = new FileInputStream(tunFd);
        this.out = new FileOutputStream(tunFd);
    }

    public void start() {
        Thread t = new Thread(new Runnable() {
            public void run() { loop(); }
        }, "np-tun");
        t.start();
        scheduler.scheduleWithFixedDelay(new Runnable() {
            public void run() { cleanup(); }
        }, 15, 15, TimeUnit.SECONDS);
    }

    public void stop() {
        running = false;
        try { in.close(); } catch (Exception ignored) {}
        for (TcpFlow f : flows.values()) closeFlow(f, false);
        for (UdpSession u : udpSessions.values()) closeUdp(u);
        pool.shutdownNow();
        scheduler.shutdownNow();
    }

    private static long now() { return System.currentTimeMillis(); }

    private static long flowKey(int dstIp, int dstPort, int srcPort) {
        return ((long) dstIp & 0xFFFFFFFFL) << 32 | ((long) (dstPort & 0xFFFF) << 16) | (srcPort & 0xFFFF);
    }

    private void loop() {
        byte[] buf = new byte[16384];
        while (running) {
            int n;
            try {
                n = in.read(buf);
            } catch (Exception e) {
                break;
            }
            if (n <= 0) {
                if (n < 0) break;
                continue;
            }
            try {
                if (n < 20) continue;
                int ver = (buf[0] >> 4) & 0xF;
                if (ver != 4) continue;
                int ihl = (buf[0] & 0xF) * 4;
                if (ihl < 20 || n < ihl) continue;
                int totalLen = Util.u16(buf, 2);
                if (totalLen < ihl || totalLen > n) totalLen = n;
                int proto = buf[9] & 0xFF;
                int srcIp = Util.i32(buf, 12);
                int dstIp = Util.i32(buf, 16);
                if (proto == 6) handleTcp(buf, ihl, totalLen, srcIp, dstIp);
                else if (proto == 17) handleUdp(buf, ihl, totalLen, srcIp, dstIp);
            } catch (Throwable t) {
                android.util.Log.w("NetPen", "packet error", t);
                stats.lastError = "包处理异常: " + t;
            }
        }
        running = false;
    }

    private void sendPacket(byte[] p) {
        if (!running) return;
        synchronized (writeLock) {
            try {
                out.write(p);
                out.flush();
            } catch (Exception e) {
                running = false;
            }
        }
    }

    // ======================= TCP =======================
    private static class TcpFlow {
        long key;
        int srcIp, srcPort, dstIp, dstPort;
        int policy;
        int action;
        String domain = "";
        long clientSeq, serverSeq;
        int clientIsn, ourIsn;
        int state = STATE_SYN_RCVD;
        Socket upstream;
        InputStream upIn;
        OutputStream upOut;
        final LinkedBlockingQueue<byte[]> outQueue = new LinkedBlockingQueue<>();
        final ByteArrayOutputStream pending = new ByteArrayOutputStream();
        long firstDataAt = 0;
        volatile boolean finFromClient, finFromServer, closed, counted;
        volatile long lastActive;
        Thread readerThread, writerThread;
        ScheduledFuture<?> decideTimer, closeTimer;
    }

    private void handleTcp(byte[] buf, int ihl, int totalLen, int srcIp, int dstIp) {
        int srcPort = Util.u16(buf, ihl);
        int dstPort = Util.u16(buf, ihl + 2);
        long seq = Util.u32(buf, ihl + 4);
        long ack = Util.u32(buf, ihl + 8);
        int dataOff = ((buf[ihl + 12] >> 4) & 0xF) * 4;
        int flags = buf[ihl + 13] & 0x3F;
        if (dataOff < 20) return;
        int payloadOff = ihl + dataOff;
        int payloadLen = totalLen - payloadOff;
        if (payloadLen < 0) payloadLen = 0;
        long key = flowKey(dstIp, dstPort, srcPort);

        if ((flags & Util.FLAG_RST) != 0) {
            TcpFlow f0 = flows.get(key);
            if (f0 != null) closeFlow(f0, false);
            return;
        }

        if ((flags & Util.FLAG_SYN) != 0 && (flags & Util.FLAG_ACK) == 0) {
            TcpFlow old = flows.get(key);
            if (old != null) closeFlow(old, false);
            int policy = RuleEngine.PROXY;
            try {
                policy = policyProvider.policyFor(6, srcPort, dstIp, dstPort);
            } catch (Throwable ignored) {}
            TcpFlow f = new TcpFlow();
            f.key = key; f.srcIp = srcIp; f.srcPort = srcPort; f.dstIp = dstIp; f.dstPort = dstPort;
            f.policy = policy;
            f.clientIsn = (int) seq;
            f.ourIsn = ThreadLocalRandom.current().nextInt();
            f.clientSeq = (seq + 1) & 0xFFFFFFFFL;
            f.serverSeq = (f.ourIsn + 1) & 0xFFFFFFFFL;
            f.lastActive = now();
            if (policy == RuleEngine.BLOCK) {
                stats.blockedConns.incrementAndGet();
                byte[] rst = Util.buildTcpPacket(dstIp, srcIp, dstPort, srcPort, 0, f.clientSeq,
                        Util.FLAG_RST | Util.FLAG_ACK, null, 0, 0);
                sendPacket(rst);
                return;
            }
            flows.put(key, f);
            byte[] synack = Util.buildTcpPacket(dstIp, srcIp, dstPort, srcPort, f.ourIsn, f.clientSeq,
                    Util.FLAG_SYN | Util.FLAG_ACK, null, 0, 0);
            sendPacket(synack);
            return;
        }

        TcpFlow f = flows.get(key);
        if (f == null) {
            if ((flags & Util.FLAG_ACK) != 0 || payloadLen > 0) {
                byte[] rst = Util.buildTcpPacket(dstIp, srcIp, dstPort, srcPort, ack,
                        (seq + payloadLen) & 0xFFFFFFFFL, Util.FLAG_RST | Util.FLAG_ACK, null, 0, 0);
                sendPacket(rst);
            }
            return;
        }

        synchronized (f) {
            if (f.closed) return;
            f.lastActive = now();
        }

        if (payloadLen > 0) {
            synchronized (f) {
                if (f.closed) return;
                long expected = f.clientSeq;
                if (seq < expected) {
                    long diff = expected - seq;
                    if (diff >= payloadLen) {
                        sendAckLocked(f);
                        return;
                    }
                    payloadOff += (int) diff;
                    payloadLen -= (int) diff;
                    seq = expected;
                }
                f.clientSeq = (seq + payloadLen) & 0xFFFFFFFFL;
            }
            onClientData(f, buf, payloadOff, payloadLen);
            synchronized (f) {
                if (!f.closed) sendAckLocked(f);
            }
        }

        if ((flags & Util.FLAG_FIN) != 0) {
            boolean close = false;
            synchronized (f) {
                if (f.closed) return;
                f.clientSeq = (f.clientSeq + 1) & 0xFFFFFFFFL;
                f.finFromClient = true;
                sendAckLocked(f);
                if (f.state == STATE_SYN_RCVD) close = true;
                else if (f.state == STATE_ESTABLISHED) f.outQueue.offer(SENTINEL);
                if (f.finFromServer) close = true;
            }
            if (close) closeFlow(f, false);
        }
    }

    private void sendAckLocked(TcpFlow f) {
        byte[] pkt = Util.buildTcpPacket(f.dstIp, f.srcIp, f.dstPort, f.srcPort, f.serverSeq, f.clientSeq,
                Util.FLAG_ACK, null, 0, 0);
        sendPacket(pkt);
    }

    private void onClientData(TcpFlow f, byte[] buf, int off, int len) {
        int state;
        synchronized (f) {
            if (f.closed) return;
            state = f.state;
            if (state == STATE_SYN_RCVD) {
                if (f.pending.size() > 32768) return;
                f.pending.write(buf, off, len);
                if (f.firstDataAt == 0) {
                    f.firstDataAt = now();
                    final TcpFlow ff = f;
                    try {
                        f.decideTimer = scheduler.schedule(new Runnable() {
                            public void run() { tryDecide(ff); }
                        }, 380, TimeUnit.MILLISECONDS);
                    } catch (Exception ignored) {}
                }
            } else if (state == STATE_CONNECTING) {
                if (f.pending.size() < 262144) f.pending.write(buf, off, len);
                return;
            } else if (state == STATE_ESTABLISHED) {
                // 在锁外入队，队列本身线程安全
            } else {
                return;
            }
        }
        if (state == STATE_SYN_RCVD) {
            tryDecide(f);
        } else if (state == STATE_ESTABLISHED) {
            f.outQueue.offer(Arrays.copyOfRange(buf, off, off + len));
        }
    }

    private void tryDecide(TcpFlow f) {
        boolean ready = false;
        String domain = null;
        int action;
        synchronized (f) {
            if (f.closed || f.state != STATE_SYN_RCVD) return;
            byte[] data = f.pending.toByteArray();
            domain = Util.sniffDomain(data, data.length);
            if (domain == null) {
                if (data.length >= 4096 || (f.firstDataAt > 0 && now() - f.firstDataAt > 400)) {
                    domain = "";
                    ready = true;
                }
            } else {
                ready = true;
            }
            if (!ready) return;
            if (domain == null) domain = "";
            f.domain = domain;
            action = f.policy;
            if (!domain.isEmpty()) action = cfg.rules.decide(domain, action);
            if (action != RuleEngine.BLOCK && Util.isLocalOrPrivateIp(f.dstIp)) action = RuleEngine.DIRECT;
            f.action = action;
            if (f.decideTimer != null) {
                f.decideTimer.cancel(false);
                f.decideTimer = null;
            }
            f.state = action == RuleEngine.BLOCK ? STATE_CLOSED : STATE_CONNECTING;
        }
        if (action == RuleEngine.BLOCK) {
            stats.blockedConns.incrementAndGet();
            stats.lastDomain = "block " + (domain.isEmpty() ? Util.intToIp(f.dstIp) : domain);
            sendRst(f);
            closeFlow(f, false);
            return;
        }
        if (action == RuleEngine.PROXY) stats.proxyConns.incrementAndGet();
        else stats.directConns.incrementAndGet();
        stats.lastDomain = domain.isEmpty() ? Util.intToIp(f.dstIp) : domain;
        final int act = action;
        final TcpFlow ff = f;
        try {
            pool.execute(new Runnable() {
                public void run() { doConnect(ff, act); }
            });
        } catch (Exception e) {
            closeFlow(f, false);
        }
    }

    private void doConnect(TcpFlow f, int action) {
        Socket s = null;
        try {
            String destHost = (f.domain != null && !f.domain.isEmpty()) ? f.domain : Util.intToIp(f.dstIp);
            if (action == RuleEngine.PROXY) {
                s = Socks5.connect(cfg.proxyHost, cfg.proxyPort, cfg.proxyUser, cfg.proxyPass,
                        destHost, f.dstPort, 8000, new Socks5.SocketFactory() {
                            public Socket newProtectedSocket() throws IOException {
                                return protector.newProtectedSocket();
                            }
                        });
            } else {
                s = protector.newProtectedSocket();
                s.connect(new InetSocketAddress(Util.intToInet(f.dstIp), f.dstPort), 8000);
                s.setTcpNoDelay(true);
                s.setSoTimeout(0);
            }
        } catch (Exception e) {
            android.util.Log.w("NetPen", "doConnect fail dest=" + f.dstIp + ":" + f.dstPort + " domain=" + f.domain + " action=" + action + " err=" + e);
            stats.lastError = "连接失败 " + (f.domain != null && !f.domain.isEmpty() ? f.domain : Util.intToIp(f.dstIp))
                    + " -> " + e.getMessage();
            sendRst(f);
            closeFlow(f, false);
            return;
        }

        boolean proceed = false;
        synchronized (f) {
            if (f.closed || f.state != STATE_CONNECTING) {
                try { s.close(); } catch (Exception ignored) {}
            } else {
                try {
                    f.upstream = s;
                    f.upIn = s.getInputStream();
                    f.upOut = s.getOutputStream();
                    f.state = STATE_ESTABLISHED;
                    f.counted = true;
                    stats.activeConns.incrementAndGet();
                    byte[] pend = f.pending.toByteArray();
                    f.pending.reset();
                    if (pend.length > 0) f.outQueue.offer(pend);
                    if (f.finFromClient) f.outQueue.offer(SENTINEL);
                    proceed = true;
                } catch (Exception e) {
                    try { s.close(); } catch (Exception ignored) {}
                    sendRstLocked(f);
                    f.state = STATE_CLOSED;
                }
            }
        }
        if (!proceed) {
            closeFlow(f, false);
            return;
        }
        android.util.Log.i("NetPen", "connected " + (f.domain != null && !f.domain.isEmpty() ? f.domain : Util.intToIp(f.dstIp))
                + ":" + f.dstPort + " via " + (action == RuleEngine.PROXY ? "proxy" : "direct"));
        Thread wt = new Thread(new Runnable() {
            public void run() { writeUpstream(f); }
        }, "np-write");
        Thread rt = new Thread(new Runnable() {
            public void run() { readUpstream(f); }
        }, "np-read");
        f.writerThread = wt;
        f.readerThread = rt;
        wt.start();
        rt.start();
    }

    private void writeUpstream(TcpFlow f) {
        try {
            while (true) {
                byte[] c = f.outQueue.take();
                if (c == SENTINEL) {
                    try { f.upOut.flush(); } catch (Exception ignored) {}
                    try { if (f.upstream != null) f.upstream.shutdownOutput(); } catch (Exception ignored) {}
                    return;
                }
                f.upOut.write(c);
                f.upOut.flush();
                stats.upBytes.addAndGet(c.length);
            }
        } catch (Exception e) {
            if (!f.closed) {
                sendRst(f);
                closeFlow(f, false);
            }
        }
    }

    private void readUpstream(TcpFlow f) {
        byte[] buf = new byte[1380];
        try {
            while (true) {
                int n = f.upIn.read(buf);
                if (n < 0) break;
                stats.downBytes.addAndGet(n);
                boolean skip = false;
                synchronized (f) {
                    if (f.closed) skip = true;
                    else {
                        byte[] pkt = Util.buildTcpPacket(f.dstIp, f.srcIp, f.dstPort, f.srcPort,
                                f.serverSeq, f.clientSeq, Util.FLAG_ACK | Util.FLAG_PSH, buf, 0, n);
                        sendPacket(pkt);
                        f.serverSeq = (f.serverSeq + n) & 0xFFFFFFFFL;
                    }
                }
                if (skip) return;
            }
            boolean closeNow = false;
            synchronized (f) {
                if (f.closed) return;
                f.finFromServer = true;
                byte[] pkt = Util.buildTcpPacket(f.dstIp, f.srcIp, f.dstPort, f.srcPort,
                        f.serverSeq, f.clientSeq, Util.FLAG_FIN | Util.FLAG_ACK, null, 0, 0);
                sendPacket(pkt);
                f.serverSeq = (f.serverSeq + 1) & 0xFFFFFFFFL;
                closeNow = f.finFromClient;
                if (!closeNow) {
                    final TcpFlow ff = f;
                    try {
                        f.closeTimer = scheduler.schedule(new Runnable() {
                            public void run() { closeFlow(ff, false); }
                        }, 4000, TimeUnit.MILLISECONDS);
                    } catch (Exception ignored) {}
                }
            }
            if (closeNow) closeFlow(f, false);
        } catch (Exception e) {
            if (!f.closed) {
                sendRst(f);
                closeFlow(f, false);
            }
        }
    }

    private void sendRst(TcpFlow f) {
        synchronized (f) { sendRstLocked(f); }
    }

    private void sendRstLocked(TcpFlow f) {
        byte[] pkt = Util.buildTcpPacket(f.dstIp, f.srcIp, f.dstPort, f.srcPort,
                f.serverSeq, f.clientSeq, Util.FLAG_RST | Util.FLAG_ACK, null, 0, 0);
        sendPacket(pkt);
    }

    private void closeFlow(TcpFlow f, boolean unused) {
        boolean wasCounted;
        synchronized (f) {
            if (f.closed) return;
            f.closed = true;
            f.state = STATE_CLOSED;
            if (f.decideTimer != null) { f.decideTimer.cancel(false); f.decideTimer = null; }
            if (f.closeTimer != null) { f.closeTimer.cancel(false); f.closeTimer = null; }
            wasCounted = f.counted;
            f.counted = false;
        }
        flows.remove(f.key, f);
        if (wasCounted) stats.activeConns.decrementAndGet();
        try { if (f.upstream != null) f.upstream.close(); } catch (Exception ignored) {}
        if (f.writerThread != null) f.writerThread.interrupt();
    }

    // ======================= UDP =======================
    private static class UdpSession {
        long key;
        int srcIp, srcPort, dstIp, dstPort;
        DatagramChannel ch;
        volatile long lastActive;
        volatile boolean closed;
        Thread thread;
    }

    private void handleUdp(byte[] buf, int ihl, int totalLen, int srcIp, int dstIp) {
        int srcPort = Util.u16(buf, ihl);
        int dstPort = Util.u16(buf, ihl + 2);
        int udpLen = Util.u16(buf, ihl + 4);
        int payloadOff = ihl + 8;
        int payloadLen = udpLen - 8;
        if (payloadLen <= 0 || payloadOff + payloadLen > totalLen) return;

        if (dstPort == 53) {
            final byte[] query = Arrays.copyOfRange(buf, payloadOff, payloadOff + payloadLen);
            final int fSrcIp = srcIp, fSrcPort = srcPort, fDstIp = dstIp;
            int policy;
            try {
                policy = policyProvider.policyFor(17, srcPort, dstIp, dstPort);
            } catch (Throwable t) {
                policy = RuleEngine.PROXY;
            }
            if (policy == RuleEngine.BLOCK) return;
            final int fPolicy = policy;
            stats.dnsQueries.incrementAndGet();
            try {
                pool.execute(new Runnable() {
                    public void run() {
                        byte[] resp = resolveDns(query, fPolicy, fDstIp);
                        if (resp != null && resp.length > 0) {
                            if (resp.length > 1400) {
                                byte[] tr = Arrays.copyOf(resp, 512);
                                tr[2] = (byte) (tr[2] | 0x02); // TC 截断，让应用改用 TCP 重试
                                resp = tr;
                            }
                            byte[] pkt = Util.buildUdpPacket(fDstIp, fSrcIp, 53, fSrcPort, resp, 0, resp.length);
                            sendPacket(pkt);
                        }
                    }
                });
            } catch (Exception ignored) {}
            return;
        }

        int policy;
        try {
            policy = policyProvider.policyFor(17, srcPort, dstIp, dstPort);
        } catch (Throwable t) {
            policy = RuleEngine.PROXY;
        }
        boolean direct = policy == RuleEngine.DIRECT || (policy != RuleEngine.BLOCK && Util.isLocalOrPrivateIp(dstIp));
        if (!direct) return; // 代理/禁止策略下的非 DNS UDP 直接丢弃
        forwardDirectUdp(buf, payloadOff, payloadLen, srcIp, srcPort, dstIp, dstPort);
    }

    private byte[] resolveDns(byte[] query, int policy, int origDstIp) {
        if (policy == RuleEngine.PROXY) {
            String[] servers = {"8.8.8.8", "1.1.1.1"};
            Exception last = null;
            for (String sv : servers) {
                try {
                    return dnsOverTcpViaSocks(sv, query);
                } catch (Exception e) {
                    last = e;
                    android.util.Log.w("NetPen", "dns via " + sv + " fail: " + e);
                }
            }
            stats.lastError = "DNS(代理) 查询失败: " + (last == null ? "" : last.getMessage());
            return null;
        }
        try {
            DatagramSocket ds = new DatagramSocket();
            try {
                protector.protect(ds);
                ds.setSoTimeout(5000);
                InetAddress addr = Util.intToInet(origDstIp);
                ds.send(new DatagramPacket(query, query.length, addr, 53));
                byte[] rb = new byte[4096];
                DatagramPacket rp = new DatagramPacket(rb, rb.length);
                ds.receive(rp);
                return Arrays.copyOf(rb, rp.getLength());
            } finally {
                ds.close();
            }
        } catch (Exception e) {
            return null;
        }
    }

    private byte[] dnsOverTcpViaSocks(String server, byte[] query) throws IOException {
        Socket s = Socks5.connect(cfg.proxyHost, cfg.proxyPort, cfg.proxyUser, cfg.proxyPass,
                server, 53, 6000, new Socks5.SocketFactory() {
                    public Socket newProtectedSocket() throws IOException {
                        return protector.newProtectedSocket();
                    }
                });
        try {
            s.setSoTimeout(8000);
            OutputStream o = s.getOutputStream();
            InputStream i = s.getInputStream();
            byte[] req = new byte[2 + query.length];
            req[0] = (byte) (query.length >> 8);
            req[1] = (byte) query.length;
            System.arraycopy(query, 0, req, 2, query.length);
            o.write(req);
            o.flush();
            byte[] lb = readFully(i, 2);
            int rl = ((lb[0] & 0xFF) << 8) | (lb[1] & 0xFF);
            if (rl <= 0 || rl > 65535) throw new IOException("DNS 应答长度异常");
            return readFully(i, rl);
        } finally {
            try { s.close(); } catch (Exception ignored) {}
        }
    }

    private static byte[] readFully(InputStream in, int n) throws IOException {
        byte[] b = new byte[n];
        int off = 0;
        while (off < n) {
            int r = in.read(b, off, n - off);
            if (r < 0) throw new IOException("连接已断开");
            off += r;
        }
        return b;
    }

    private void forwardDirectUdp(byte[] buf, int payloadOff, int payloadLen, int srcIp, int srcPort, int dstIp, int dstPort) {
        long key = flowKey(dstIp, dstPort, srcPort);
        UdpSession us = udpSessions.get(key);
        if (us == null) {
            try {
                final UdpSession nu = new UdpSession();
                nu.key = key; nu.srcIp = srcIp; nu.srcPort = srcPort; nu.dstIp = dstIp; nu.dstPort = dstPort;
                nu.ch = DatagramChannel.open();
                protector.protect(nu.ch.socket());
                nu.ch.connect(new InetSocketAddress(Util.intToInet(dstIp), dstPort));
                nu.lastActive = now();
                UdpSession prev = udpSessions.putIfAbsent(key, nu);
                if (prev != null) {
                    try { nu.ch.close(); } catch (Exception ignored) {}
                    us = prev;
                } else {
                    us = nu;
                    Thread t = new Thread(new Runnable() {
                        public void run() { udpReader(nu); }
                    }, "np-udp");
                    nu.thread = t;
                    t.start();
                }
            } catch (Exception e) {
                return;
            }
        }
        try {
            us.lastActive = now();
            us.ch.write(ByteBuffer.wrap(buf, payloadOff, payloadLen));
            stats.upBytes.addAndGet(payloadLen);
        } catch (Exception ignored) {}
    }

    private void udpReader(UdpSession us) {
        ByteBuffer bb = ByteBuffer.allocate(65535);
        try {
            while (running && !us.closed) {
                bb.clear();
                int n = us.ch.read(bb);
                if (n <= 0) continue;
                us.lastActive = now();
                stats.downBytes.addAndGet(n);
                byte[] pkt = Util.buildUdpPacket(us.dstIp, us.srcIp, us.dstPort, us.srcPort, bb.array(), 0, n);
                sendPacket(pkt);
            }
        } catch (Exception ignored) {}
    }

    private void closeUdp(UdpSession us) {
        if (us.closed) return;
        us.closed = true;
        udpSessions.remove(us.key, us);
        try { us.ch.close(); } catch (Exception ignored) {}
    }

    private void cleanup() {
        try {
            long t = now();
            Iterator<Map.Entry<Long, TcpFlow>> it = flows.entrySet().iterator();
            while (it.hasNext()) {
                TcpFlow f = it.next().getValue();
                if (f.closed || (t - f.lastActive > 180000 && f.state == STATE_ESTABLISHED)
                        || (f.state == STATE_SYN_RCVD && t - f.lastActive > 30000)) {
                    closeFlow(f, false);
                }
            }
            Iterator<Map.Entry<Long, UdpSession>> uit = udpSessions.entrySet().iterator();
            while (uit.hasNext()) {
                UdpSession u = uit.next().getValue();
                if (t - u.lastActive > 60000) closeUdp(u);
            }
        } catch (Throwable ignored) {}
    }
}