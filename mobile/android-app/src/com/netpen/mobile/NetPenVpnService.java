package com.netpen.mobile;

import android.app.Notification;
import android.app.NotificationChannel;
import android.app.NotificationManager;
import android.app.PendingIntent;
import android.content.Context;
import android.content.Intent;
import android.content.pm.PackageManager;
import android.net.ConnectivityManager;
import android.net.Network;
import android.net.NetworkCapabilities;
import android.net.VpnService;
import android.os.Build;
import android.os.ParcelFileDescriptor;

import java.io.IOException;
import java.net.DatagramSocket;
import java.net.InetAddress;
import java.net.InetSocketAddress;
import java.net.Socket;

/** 安卓 VPN 服务：建立 TUN 并启动 Tun2Socks 分流引擎。 */
public class NetPenVpnService extends VpnService implements Tun2Socks.Protector {
    public static final String ACTION_START = "com.netpen.mobile.action.START";
    public static final String ACTION_STOP = "com.netpen.mobile.action.STOP";

    private static final String CHANNEL_ID = "netpen_vpn";
    private static final int NOTIFY_ID = 1001;
    public static final String TUN_ADDR = "10.111.222.1";

    public static volatile boolean running = false;
    public static volatile String lastError = "";
    public static volatile Stats stats = new Stats();

    private ParcelFileDescriptor pfd;
    private Tun2Socks engine;
    private ConnectivityManager cm;
    private PackageManager pm;
    private InetAddress tunAddress;

    @Override
    public void onCreate() {
        super.onCreate();
        PluginServer.start(getApplicationContext());   // 分流运行期间也保持随身智能体插件接口可用
        cm = (ConnectivityManager) getSystemService(Context.CONNECTIVITY_SERVICE);
        pm = getPackageManager();
        try { tunAddress = InetAddress.getByName(TUN_ADDR); } catch (Exception ignored) {}
        NotificationManager nm = (NotificationManager) getSystemService(Context.NOTIFICATION_SERVICE);
        if (Build.VERSION.SDK_INT >= 26) {
            NotificationChannel ch = new NotificationChannel(CHANNEL_ID, "NetPen 分流", NotificationManager.IMPORTANCE_LOW);
            ch.setDescription("本机分流运行状态");
            nm.createNotificationChannel(ch);
        }
    }

    @Override
    public int onStartCommand(Intent intent, int flags, int startId) {
        String action = intent == null ? null : intent.getAction();
        if (ACTION_STOP.equals(action)) {
            stopVpn();
            return START_NOT_STICKY;
        }
        if (ACTION_START.equals(action)) {
            startVpn();
            return START_STICKY;
        }
        if (!running) stopSelf();
        return START_NOT_STICKY;
    }

    private void fail(String msg) {
        android.util.Log.w("NetPen", "vpn fail: " + msg);
        lastError = msg;
        running = false;
        try { stopForeground(true); } catch (Exception ignored) {}
        stopSelf();
    }

    private void startVpn() {
        android.util.Log.i("NetPen", "startVpn enter running=" + running);
        if (running) return;
        lastError = "";
        stats = new Stats();
        try {
            String mode = Prefs.upstreamMode(this);
            String host, user = "", pass = "";
            int port;
            if (Prefs.MODE_AUTO.equals(mode)) {
                host = Prefs.autoHost(this);
                port = Prefs.autoRelayPort(this);
                // 桥接 v1.1 起中继强制账号密码认证：配对/同步时已自动保存，这里直接带上，无需用户手输
                user = Prefs.autoRelayUser(this);
                pass = Prefs.autoRelayPass(this);
                if (host == null || host.isEmpty()) {
                    fail("尚未配对电脑：请先在“代理上游”里扫描电脑并输入配对码，或切换到手动 SOCKS5");
                    return;
                }
            } else {
                host = Prefs.manualHost(this).trim();
                port = Prefs.manualPort(this);
                user = Prefs.manualUser(this);
                pass = Prefs.manualPass(this);
                if (host.isEmpty() || port < 1 || port > 65535) {
                    fail("请在“代理上游”填写有效的 SOCKS5 地址和端口");
                    return;
                }
            }
            java.util.List<String> pkgs = Prefs.tunnelPackages(this);
            if (pkgs.isEmpty()) {
                fail("请先在“接管的应用”里选择至少一个 App");
                return;
            }

            Builder b = new Builder();
            b.setSession("NetPen 手机版");
            b.setMtu(1500);
            b.addAddress(TUN_ADDR, 24);
            b.addRoute("0.0.0.0", 0);
            b.addDnsServer("223.5.5.5");
            // 注意：Android 的 VpnService.Builder 不允许同时调用 addAllowedApplication 和 addDisallowedApplication。
            // 这里只用 addAllowedApplication 白名单模式——只有勾选的 App 进入 VPN，本应用自身不在名单内天然直连。
            int allowed = 0;
            StringBuilder errs = new StringBuilder();
            for (String p : pkgs) {
                try {
                    b.addAllowedApplication(p);
                    allowed++;
                } catch (Exception e) {
                    android.util.Log.w("NetPen", "addAllowedApplication " + p + " failed: " + e);
                    errs.append(p).append(" ");
                }
            }
            if (allowed == 0) {
                fail("无法接管所选应用（" + errs.toString().trim() + "），请重新选择要接管的 App");
                return;
            }
            android.util.Log.i("NetPen", "allowed apps=" + allowed + " errs=" + errs);
            pfd = b.establish();
            android.util.Log.i("NetPen", "establish pfd=" + pfd);
            if (pfd == null) {
                fail("系统未授予 VPN 权限，无法启动分流");
                return;
            }

            Tun2Socks.Config cfg = new Tun2Socks.Config();
            cfg.proxyHost = host;
            cfg.proxyPort = port;
            cfg.proxyUser = user == null ? "" : user;
            cfg.proxyPass = pass == null ? "" : pass;
            cfg.rules = RuleEngine.parse(Prefs.domainRules(this));
            stats.upstream = host + ":" + port;

            startForeground(NOTIFY_ID, buildNotification(host + ":" + port));
            engine = new Tun2Socks(pfd.getFileDescriptor(), this, new Tun2Socks.PolicyProvider() {
                public int policyFor(int protocol, int srcPort, int dstIp, int dstPort) {
                    return resolvePolicy(protocol, srcPort, dstIp, dstPort);
                }
            }, cfg, stats);
            running = true;
            engine.start();
        } catch (Throwable t) {
            fail("启动失败: " + t);
        }
    }

    private int resolvePolicy(int protocol, int srcPort, int dstIp, int dstPort) {
        try {
            InetSocketAddress local = new InetSocketAddress(tunAddress, srcPort);
            InetSocketAddress remote = new InetSocketAddress(Util.intToInet(dstIp), dstPort);
            int uid = cm.getConnectionOwnerUid(protocol, local, remote);
            if (uid >= 0) {
                String[] pkgs = pm.getPackagesForUid(uid);
                if (pkgs != null && pkgs.length > 0) {
                    return Prefs.appPolicy(this, pkgs[0]);
                }
            }
        } catch (Throwable ignored) {}
        return RuleEngine.PROXY;
    }

    private Notification buildNotification(String upstream) {
        Intent open = new Intent(this, MainActivity.class);
        open.setFlags(Intent.FLAG_ACTIVITY_SINGLE_TOP | Intent.FLAG_ACTIVITY_CLEAR_TOP);
        PendingIntent pi = PendingIntent.getActivity(this, 0, open,
                Build.VERSION.SDK_INT >= 23 ? PendingIntent.FLAG_IMMUTABLE : 0);
        Intent stop = new Intent(this, NetPenVpnService.class);
        stop.setAction(ACTION_STOP);
        PendingIntent spi = PendingIntent.getService(this, 1, stop,
                Build.VERSION.SDK_INT >= 23 ? PendingIntent.FLAG_IMMUTABLE : 0);
        Notification.Builder nb = Build.VERSION.SDK_INT >= 26
                ? new Notification.Builder(this, CHANNEL_ID)
                : new Notification.Builder(this);
        nb.setContentTitle("NetPen 分流运行中")
                .setContentText("上游 " + upstream)
                .setSmallIcon(R.drawable.ic_stat)
                .setContentIntent(pi)
                .setOngoing(true)
                .addAction(new Notification.Action.Builder(null, "停止分流", spi).build());
        return nb.build();
    }

    private void stopVpn() {
        running = false;
        if (engine != null) {
            try { engine.stop(); } catch (Exception ignored) {}
            engine = null;
        }
        if (pfd != null) {
            try { pfd.close(); } catch (Exception ignored) {}
            pfd = null;
        }
        try { stopForeground(true); } catch (Exception ignored) {}
        stopSelf();
    }

    @Override
    public void onRevoke() {
        stopVpn();
    }

    @Override
    public void onDestroy() {
        stopVpn();
        super.onDestroy();
    }

    // ---- Tun2Socks.Protector ----
    // 说明：部分 ROM（如荣耀 MagicOS）上 VpnService.protect(Socket) 对“未连接的 Socket”可能返回 false，
    // 这里做了兜底：先 bind 分配 fd 再 protect；仍失败则用 底层 Network.bindSocket() 把流量钉在 Wi-Fi/移动网上。
    @Override
    public Socket newProtectedSocket() throws IOException {
        Socket s = new Socket();
        if (protect(s)) return s;
        android.util.Log.w("NetPen", "protect 失败，尝试 bind 后再试 fd=" + fdOf(s));
        try {
            s.bind(new InetSocketAddress(InetAddress.getByName("0.0.0.0"), 0));
        } catch (Exception e) {
            android.util.Log.w("NetPen", "bind 后仍不可用: " + e);
        }
        if (protect(s)) return s;
        android.util.Log.w("NetPen", "protect 仍失败 fd=" + fdOf(s));
        try { s.close(); } catch (Exception ignored) {}
        throw new IOException("VPN protect 失败");
    }

    private static String fdOf(Socket s) {
        try {
            ParcelFileDescriptor p = ParcelFileDescriptor.fromSocket(s);
            int fd = p.getFd();
            p.close();
            return String.valueOf(fd);
        } catch (Throwable t) {
            return "?(" + t + ")";
        }
    }

    @Override
    public boolean protect(Socket s) {
        try { if (super.protect(s)) return true; } catch (Throwable t) { android.util.Log.w("NetPen", "protect(Socket) 异常: " + t); }
        Network n = pickUnderlyingNetwork();
        if (n != null) {
            try { n.bindSocket(s); return true; } catch (Throwable t) { android.util.Log.w("NetPen", "bindSocket(Socket) 失败: " + t); }
        }
        return false;
    }

    @Override
    public boolean protect(DatagramSocket s) {
        try { if (super.protect(s)) return true; } catch (Throwable t) { android.util.Log.w("NetPen", "protect(Datagram) 异常: " + t); }
        Network n = pickUnderlyingNetwork();
        if (n != null) {
            try { n.bindSocket(s); return true; } catch (Throwable t) { android.util.Log.w("NetPen", "bindSocket(Datagram) 失败: " + t); }
        }
        return false;
    }

    /** 挑选一个非 VPN 的底层网络（优先 Wi-Fi，其次以太网/移动数据）。 */
    private Network pickUnderlyingNetwork() {
        try {
            Network fallback = null;
            for (Network n : cm.getAllNetworks()) {
                NetworkCapabilities nc = cm.getNetworkCapabilities(n);
                if (nc == null) continue;
                if (nc.hasTransport(NetworkCapabilities.TRANSPORT_VPN)) continue;
                if (!nc.hasCapability(NetworkCapabilities.NET_CAPABILITY_INTERNET)) continue;
                if (nc.hasTransport(NetworkCapabilities.TRANSPORT_WIFI)) return n;
                if (nc.hasTransport(NetworkCapabilities.TRANSPORT_ETHERNET)) return n;
                if (nc.hasTransport(NetworkCapabilities.TRANSPORT_CELLULAR)) fallback = n;
            }
            return fallback;
        } catch (Throwable t) {
            return null;
        }
    }
}