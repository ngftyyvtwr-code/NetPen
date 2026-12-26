package com.netpen.mobile;

import android.app.Activity;
import android.app.AlertDialog;
import android.app.NotificationManager;
import android.content.Context;
import android.content.Intent;
import android.content.pm.ApplicationInfo;
import android.content.pm.PackageManager;
import android.content.pm.ResolveInfo;
import android.graphics.Color;
import android.graphics.Typeface;
import android.graphics.drawable.GradientDrawable;
import android.net.VpnService;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.text.Editable;
import android.text.InputType;
import android.text.TextWatcher;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.view.WindowManager;
import android.widget.ArrayAdapter;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.EditText;
import android.widget.FrameLayout;
import android.widget.LinearLayout;
import android.widget.ListView;
import android.widget.RadioButton;
import android.widget.RadioGroup;
import android.widget.ScrollView;
import android.widget.Switch;
import android.widget.TextView;
import android.widget.Toast;

import org.json.JSONArray;
import org.json.JSONObject;

import java.util.ArrayList;
import java.util.Collections;
import java.util.Comparator;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Locale;
import java.util.Map;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

public class MainActivity extends Activity {
    private static final int REQ_VPN = 1001;
    private static final int REQ_NOTIF = 1002;

    private static final int C_BG = 0xFFF3F6FB;
    private static final int C_PANEL = 0xFFFFFFFF;
    private static final int C_LINE = 0xFFDFE5EF;
    private static final int C_TXT = 0xFF1B2944;
    private static final int C_MUTED = 0xFF5B6B84;
    private static final int C_ACCENT = 0xFF4A52D9;
    private static final int C_MINT = 0xFF008369;
    private static final int C_RED = 0xFFBF384C;
    private static final int C_AMBER = 0xFF97601C;

    private static final int TAB_LOCAL = 0, TAB_REMOTE = 1, TAB_SETTINGS = 2;

    private int currentTab = TAB_LOCAL;
    private final Handler ui = new Handler(Looper.getMainLooper());
    private final ExecutorService bg = Executors.newSingleThreadExecutor();
    private final ExecutorService bg2 = Executors.newSingleThreadExecutor();

    // 顶部/底部
    private TextView[] navItems = new TextView[3];
    private ScrollView[] tabViews = new ScrollView[3];

    // ---------- Tab1 本机分流 ----------
    private Switch vpnSwitch;
    private boolean switchGuard = false;
    private TextView vpnStateText;
    private TextView vpnInfoText;
    private TextView vpnErrorText;
    private RadioButton rbAuto, rbManual;
    private LinearLayout autoBox, manualBox;
    private TextView autoStatusText;
    private EditText manualHost, manualPort, manualUser, manualPass;
    private TextView appsSummary;
    private EditText domainRulesEdit;

    // ---------- Tab2 远程管理 ----------
    private TextView remoteConnText;
    private LinearLayout remotePairedBox, remoteUnpairedBox;
    private EditText remoteIpEdit, remotePortEdit;
    private TextView svcStateText, svcInfoText, svcFeedback;
    private LinearLayout accelContainer;
    private String lastAccelJson = "";
    private EditText remoteRulesEdit;
    private TextView remoteRulesFeedback;
    private String remoteRulesRevision = "";
    private String remoteRulesDisk = "";
    private TextView remoteStatsText;
    private TextView remoteLogText;
    private JSONObject remoteInfo = null;
    private long lastRemoteRulesLoad = 0;
    private boolean remoteBusy = false;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        getWindow().setSoftInputMode(WindowManager.LayoutParams.SOFT_INPUT_ADJUST_RESIZE);
        setContentView(buildRoot());
        PluginServer.start(getApplicationContext());   // 随身智能体插件接口（仅本机回环 127.0.0.1:8799）
        selectTab(TAB_LOCAL);
        refreshLocalUi();
        refreshRemoteConnUi();
        requestNotifPermissionIfNeeded();
    }

    @Override
    protected void onResume() {
        super.onResume();
        lastAutoSync = 0;   // 回到 App 立即向电脑同步一次（上游 / 中继端口 / 中继账号密码）
        ui.removeCallbacks(tick);
        ui.post(tick);
    }

    @Override
    protected void onPause() {
        super.onPause();
        ui.removeCallbacks(tick);
    }

    @Override
    protected void onDestroy() {
        super.onDestroy();
        bg.shutdownNow();
        bg2.shutdownNow();
    }

    private final Runnable tick = new Runnable() {
        public void run() {
            refreshLocalUi();
            syncAutoInfo();
            if (currentTab == TAB_REMOTE && hasRemote() && System.currentTimeMillis() - lastRemoteRefresh > 2500) {
                lastRemoteRefresh = System.currentTimeMillis();
                refreshRemote();
            }
            ui.postDelayed(this, 1000);
        }
    };
    private long lastRemoteRefresh = 0;

    // ================= 基础控件工具 =================
    private int dp(float v) { return (int) (v * getResources().getDisplayMetrics().density + 0.5f); }

    private GradientDrawable drawable(int color, float radiusDp, int strokeColor) {
        GradientDrawable g = new GradientDrawable();
        g.setColor(color);
        g.setCornerRadius(dp(radiusDp));
        if (strokeColor != 0) g.setStroke(Math.max(1, dp(1)), strokeColor);
        return g;
    }

    private TextView text(String s, float sp, int color, boolean bold) {
        TextView t = new TextView(this);
        t.setText(s);
        t.setTextSize(sp);
        t.setTextColor(color);
        if (bold) t.setTypeface(Typeface.DEFAULT_BOLD);
        t.setLineSpacing(0, 1.15f);
        return t;
    }

    private Button button(String s, boolean primary) {
        Button b = new Button(this);
        b.setText(s);
        b.setAllCaps(false);
        b.setTextSize(13);
        b.setMinHeight(dp(38));
        b.setMinimumHeight(dp(38));
        b.setPadding(dp(12), dp(4), dp(12), dp(4));
        if (primary) {
            b.setBackground(drawable(C_ACCENT, 9, 0));
            b.setTextColor(Color.WHITE);
        } else {
            b.setBackground(drawable(Color.WHITE, 9, 0xFFD8DFEB));
            b.setTextColor(C_TXT);
        }
        return b;
    }

    private EditText edit(String hint, String value, int inputType) {
        EditText e = new EditText(this);
        e.setHint(hint);
        e.setText(value == null ? "" : value);
        e.setTextSize(14);
        e.setInputType(inputType);
        e.setTextColor(C_TXT);
        e.setHintTextColor(0xFF9AA6BC);
        e.setBackground(drawable(0xFFFAFBFE, 8, C_LINE));
        e.setPadding(dp(10), dp(8), dp(10), dp(8));
        return e;
    }

    private LinearLayout row() {
        LinearLayout r = new LinearLayout(this);
        r.setOrientation(LinearLayout.HORIZONTAL);
        r.setGravity(Gravity.CENTER_VERTICAL);
        return r;
    }

    private LinearLayout card() {
        LinearLayout c = new LinearLayout(this);
        c.setOrientation(LinearLayout.VERTICAL);
        c.setBackground(drawable(C_PANEL, 14, C_LINE));
        int p = dp(15);
        c.setPadding(p, p, p, p);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        lp.topMargin = dp(11);
        c.setLayoutParams(lp);
        return c;
    }

    private View divider() {
        View v = new View(this);
        v.setBackgroundColor(C_LINE);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, Math.max(1, dp(1)));
        lp.topMargin = dp(10);
        lp.bottomMargin = dp(10);
        v.setLayoutParams(lp);
        return v;
    }

    private void addRow(LinearLayout parent, View... views) {
        LinearLayout r = row();
        for (int i = 0; i < views.length; i++) {
            View v = views[i];
            LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, v instanceof TextView && !(v instanceof Button) ? 1f : 0f);
            if (i > 0) lp.leftMargin = dp(8);
            r.addView(v, lp);
        }
        parent.addView(r);
    }

    private Button smallButton(String s) {
        Button b = button(s, false);
        b.setTextSize(12);
        b.setMinHeight(dp(34));
        b.setMinimumHeight(dp(34));
        b.setPadding(dp(10), dp(2), dp(10), dp(2));
        return b;
    }

    private void toast(String s) {
        Toast.makeText(this, s, Toast.LENGTH_SHORT).show();
    }

    private void requestNotifPermissionIfNeeded() {
        if (Build.VERSION.SDK_INT >= 33) {
            NotificationManager nm = (NotificationManager) getSystemService(Context.NOTIFICATION_SERVICE);
            if (nm != null && !nm.areNotificationsEnabled()) {
                try { requestPermissions(new String[]{"android.permission.POST_NOTIFICATIONS"}, REQ_NOTIF); } catch (Exception ignored) {}
            }
        }
    }

    // ================= 根布局 =================
    private View buildRoot() {
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setBackgroundColor(C_BG);

        LinearLayout header = new LinearLayout(this);
        header.setOrientation(LinearLayout.HORIZONTAL);
        header.setGravity(Gravity.CENTER_VERTICAL);
        header.setPadding(dp(18), dp(12), dp(18), dp(8));
        TextView title = text("NetPen", 23, C_ACCENT, true);
        header.addView(title);
        TextView sub = text(" 手机版", 15, C_MUTED, false);
        header.addView(sub);
        View sp = new View(this);
        header.addView(sp, new LinearLayout.LayoutParams(0, 1, 1f));
        TextView badge = text("1.3.5 · Mobile", 11, C_MUTED, false);
        header.addView(badge);
        root.addView(header);

        FrameLayout content = new FrameLayout(this);
        LinearLayout.LayoutParams clp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f);
        root.addView(content, clp);

        tabViews[TAB_LOCAL] = wrapScroll(buildLocalTab());
        tabViews[TAB_REMOTE] = wrapScroll(buildRemoteTab());
        tabViews[TAB_SETTINGS] = wrapScroll(buildSettingsTab());
        for (int i = 0; i < 3; i++) content.addView(tabViews[i]);

        View line = new View(this);
        line.setBackgroundColor(C_LINE);
        root.addView(line, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, Math.max(1, dp(1))));

        LinearLayout nav = new LinearLayout(this);
        nav.setOrientation(LinearLayout.HORIZONTAL);
        nav.setBackgroundColor(Color.WHITE);
        nav.setPadding(0, dp(4), 0, dp(6));
        String[] names = {"本机分流", "远程管理", "设置"};
        for (int i = 0; i < 3; i++) {
            final int idx = i;
            TextView tv = text(names[i], 13, C_MUTED, false);
            tv.setGravity(Gravity.CENTER);
            tv.setPadding(0, dp(10), 0, dp(10));
            tv.setOnClickListener(new View.OnClickListener() {
                public void onClick(View v) { selectTab(idx); }
            });
            nav.addView(tv, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
            navItems[i] = tv;
        }
        root.addView(nav);
        return root;
    }

    private ScrollView wrapScroll(View child) {
        ScrollView sv = new ScrollView(this);
        sv.setFillViewport(true);
        sv.setScrollbarFadingEnabled(false);
        sv.addView(child, new ViewGroup.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT));
        return sv;
    }

    private LinearLayout page() {
        LinearLayout l = new LinearLayout(this);
        l.setOrientation(LinearLayout.VERTICAL);
        l.setPadding(dp(12), 0, dp(12), dp(20));
        return l;
    }

    private void selectTab(int idx) {
        currentTab = idx;
        for (int i = 0; i < 3; i++) {
            tabViews[i].setVisibility(i == idx ? View.VISIBLE : View.GONE);
            navItems[i].setTextColor(i == idx ? C_ACCENT : C_MUTED);
            navItems[i].setTypeface(i == idx ? Typeface.DEFAULT_BOLD : Typeface.DEFAULT);
        }
        if (idx == TAB_REMOTE && hasRemote()) {
            lastRemoteRefresh = 0;
            refreshRemote();
        }
    }

    // ================= Tab1 本机分流 =================
    private View buildLocalTab() {
        LinearLayout page = page();

        // ---- 状态卡片 ----
        LinearLayout c1 = card();
        LinearLayout top = row();
        LinearLayout left = new LinearLayout(this);
        left.setOrientation(LinearLayout.VERTICAL);
        left.addView(text("本机分流", 16, C_TXT, true));
        vpnStateText = text("已停止", 13, C_MUTED, false);
        left.addView(vpnStateText);
        top.addView(left, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        vpnSwitch = new Switch(this);
        top.addView(vpnSwitch);
        c1.addView(top);
        c1.addView(divider());
        vpnInfoText = text("尚未启动。打开开关后，仅“接管的应用”里的 App 会按规则分流。", 12.5f, C_MUTED, false);
        c1.addView(vpnInfoText);
        vpnErrorText = text("", 12.5f, C_RED, false);
        vpnErrorText.setVisibility(View.GONE);
        c1.addView(vpnErrorText);
        vpnSwitch.setOnCheckedChangeListener(new android.widget.CompoundButton.OnCheckedChangeListener() {
            public void onCheckedChanged(android.widget.CompoundButton buttonView, boolean isChecked) {
                if (switchGuard) return;
                if (isChecked) startVpnFlow();
                else stopVpnFlow();
            }
        });
        page.addView(c1);

        // ---- 上游卡片 ----
        LinearLayout c2 = card();
        c2.addView(text("代理上游", 15, C_TXT, true));
        RadioGroup rg = new RadioGroup(this);
        rg.setOrientation(RadioGroup.HORIZONTAL);
        rbAuto = new RadioButton(this);
        rbAuto.setText("自动（电脑 NetPen）");
        rbAuto.setTextSize(13);
        rbAuto.setTextColor(C_TXT);
        rbManual = new RadioButton(this);
        rbManual.setText("手动 SOCKS5");
        rbManual.setTextSize(13);
        rbManual.setTextColor(C_TXT);
        rg.addView(rbAuto);
        rg.addView(rbManual);
        LinearLayout.LayoutParams rglp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        rglp.topMargin = dp(4);
        c2.addView(rg, rglp);

        autoBox = new LinearLayout(this);
        autoBox.setOrientation(LinearLayout.VERTICAL);
        autoStatusText = text("尚未扫描电脑。点击「扫描电脑」自动发现同一 Wi-Fi 下运行 NetPen 手机桥接的电脑，并借用它的代理上游。", 12.5f, C_MUTED, false);
        autoBox.addView(autoStatusText);
        Button scanBtn = button("扫描电脑并配对", true);
        LinearLayout.LayoutParams sblp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        sblp.topMargin = dp(8);
        autoBox.addView(scanBtn, sblp);
        scanBtn.setOnClickListener(new View.OnClickListener() {
            public void onClick(View v) { doScanAndPair(); }
        });
        c2.addView(autoBox);

        manualBox = new LinearLayout(this);
        manualBox.setOrientation(LinearLayout.VERTICAL);
        manualBox.addView(labelSmall("SOCKS5 服务器"));
        manualHost = edit("例如 192.168.137.1 或代理服务器 IP", Prefs.manualHost(this), InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_URI);
        manualBox.addView(manualHost);
        LinearLayout portRow = row();
        LinearLayout hostCol = new LinearLayout(this);
        hostCol.setOrientation(LinearLayout.VERTICAL);
        hostCol.addView(labelSmall("端口"));
        manualPort = edit("7890", String.valueOf(Prefs.manualPort(this)), InputType.TYPE_CLASS_NUMBER);
        hostCol.addView(manualPort);
        portRow.addView(hostCol, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        LinearLayout userCol = new LinearLayout(this);
        userCol.setOrientation(LinearLayout.VERTICAL);
        userCol.addView(labelSmall("用户名（可选）"));
        manualUser = edit("", Prefs.manualUser(this), InputType.TYPE_CLASS_TEXT);
        userCol.addView(manualUser);
        LinearLayout.LayoutParams uclp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        uclp.leftMargin = dp(8);
        portRow.addView(userCol, uclp);
        manualBox.addView(portRow, topMargin(6));
        manualBox.addView(labelSmall("密码（可选）"), topMargin(6));
        manualPass = edit("", Prefs.manualPass(this), InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_PASSWORD);
        manualBox.addView(manualPass);
        manualBox.addView(text("注意：手动填写的代理必须手机能直接访问；电脑本机 127.0.0.1 的加速器请用“自动”模式（经电脑中继）。", 11.5f, C_AMBER, false), topMargin(6));
        c2.addView(manualBox);

        TextWatcher manualWatcher = new TextWatcher() {
            public void beforeTextChanged(CharSequence s, int start, int count, int after) {}
            public void onTextChanged(CharSequence s, int start, int before, int count) {}
            public void afterTextChanged(Editable s) { saveManual(); }
        };
        manualHost.addTextChangedListener(manualWatcher);
        manualPort.addTextChangedListener(manualWatcher);
        manualUser.addTextChangedListener(manualWatcher);
        manualPass.addTextChangedListener(manualWatcher);

        boolean auto = Prefs.MODE_AUTO.equals(Prefs.upstreamMode(this));
        rbAuto.setChecked(auto);
        rbManual.setChecked(!auto);
        autoBox.setVisibility(auto ? View.VISIBLE : View.GONE);
        manualBox.setVisibility(auto ? View.GONE : View.VISIBLE);
        rg.setOnCheckedChangeListener(new RadioGroup.OnCheckedChangeListener() {
            public void onCheckedChanged(RadioGroup group, int checkedId) {
                boolean isAuto = checkedId == rbAuto.getId();
                Prefs.setUpstreamMode(MainActivity.this, isAuto ? Prefs.MODE_AUTO : Prefs.MODE_MANUAL);
                autoBox.setVisibility(isAuto ? View.VISIBLE : View.GONE);
                manualBox.setVisibility(isAuto ? View.GONE : View.VISIBLE);
                refreshAutoStatus();
            }
        });
        page.addView(c2);
        refreshAutoStatus();

        // ---- 接管的应用 ----
        LinearLayout c3 = card();
        LinearLayout h3 = row();
        h3.addView(text("接管的应用", 15, C_TXT, true), new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        Button pickBtn = smallButton("选择应用");
        h3.addView(pickBtn);
        c3.addView(h3);
        appsSummary = text("", 12.5f, C_MUTED, false);
        c3.addView(appsSummary, topMargin(8));
        pickBtn.setOnClickListener(new View.OnClickListener() {
            public void onClick(View v) { showAppPicker(); }
        });
        page.addView(c3);

        // ---- 域名规则 ----
        LinearLayout c4 = card();
        c4.addView(text("域名规则", 15, C_TXT, true));
        c4.addView(text("每行一条：域名模式 + 策略（proxy 走代理 / direct 直连 / block 禁止）。支持 *.example.com 与 *。未命中时按应用自身的策略。", 12, C_MUTED, false), topMargin(4));
        domainRulesEdit = edit("", Prefs.domainRules(this), InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_MULTI_LINE | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS);
        domainRulesEdit.setTypeface(Typeface.MONOSPACE);
        domainRulesEdit.setTextSize(12.5f);
        domainRulesEdit.setMinLines(5);
        domainRulesEdit.setGravity(Gravity.TOP | Gravity.START);
        domainRulesEdit.setHorizontallyScrolling(false);
        c4.addView(domainRulesEdit, topMargin(8));
        domainRulesEdit.addTextChangedListener(new TextWatcher() {
            public void beforeTextChanged(CharSequence s, int start, int count, int after) {}
            public void onTextChanged(CharSequence s, int start, int before, int count) {}
            public void afterTextChanged(Editable s) { Prefs.setDomainRules(MainActivity.this, s.toString()); }
        });
        Button ruleHelp = smallButton("查看示例");
        ruleHelp.setOnClickListener(new View.OnClickListener() {
            public void onClick(View v) {
                new AlertDialog.Builder(MainActivity.this)
                        .setTitle("域名规则示例")
                        .setMessage("*.openai.com proxy\n*.google.com proxy\n*.youtube.com proxy\n*.baidu.com direct\nads.example.com block\n\n说明：\n· 从上到下匹配，第一条命中生效\n· 只对“走代理”的应用生效（直连/禁止的应用不受域名规则影响）\n· 通过 TLS SNI 或 HTTP Host 识别域名")
                        .setPositiveButton("知道了", null).show();
            }
        });
        c4.addView(ruleHelp, topMargin(8));
        page.addView(c4);

        // ---- 说明 ----
        LinearLayout c5 = card();
        c5.addView(text("工作方式", 15, C_TXT, true));
        c5.addView(text("· 只有「接管的应用」里的 App 流量会进入手机 VPN，其他 App 完全不受影响。\n· 每个被接管的 App 可选：走代理 / 直连 / 禁止联网。\n· 走代理的 App：TCP 和 DNS 通过 SOCKS5 上游转发；非 DNS 的 UDP 会被丢弃（与 NetPen 桌面端一致）。\n· 局域网地址始终直连，方便访问路由器与电脑。", 12.5f, C_MUTED, false), topMargin(6));
        page.addView(c5);

        refreshAppsSummary();
        return page;
    }

    private TextView labelSmall(String s) {
        TextView t = text(s, 11.5f, C_MUTED, false);
        return t;
    }

    private LinearLayout.LayoutParams topMargin(int dp) {
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        lp.topMargin = dp(dp);
        return lp;
    }

    private void saveManual() {
        int port = 7890;
        try { port = Integer.parseInt(manualPort.getText().toString().trim()); } catch (Exception ignored) {}
        Prefs.setManual(this, manualHost.getText().toString().trim(), port,
                manualUser.getText().toString().trim(), manualPass.getText().toString());
    }

    private void refreshAutoStatus() {
        String host = Prefs.autoHost(this);
        if (host == null || host.isEmpty()) {
            autoStatusText.setText("尚未扫描电脑。点击「扫描电脑并配对」自动发现同一 Wi-Fi 下运行 NetPen 手机桥接的电脑，并借用它的代理上游。");
            autoStatusText.setTextColor(C_MUTED);
        } else {
            String up = Prefs.autoUpstream(this);
            boolean hasAuth = !Prefs.autoRelayUser(this).isEmpty();
            String pub = Prefs.autoPublicHost(this);
            String pubLine = "";
            if (pub != null && !pub.isEmpty()) {
                pubLine = "\n电脑公网地址 " + pub + "（" + (pub.equals(host) ? "当前正在使用" : "异地连不上时自动切换") + "）";
            }
            autoStatusText.setText("已配对电脑 " + Prefs.autoName(this) + "（" + host + "）\n代理上游 " + (up == null || up.isEmpty() ? "未知" : up)
                    + "，经电脑中继 " + host + ":" + Prefs.autoRelayPort(this) + " 转发"
                    + (hasAuth ? "（已自动获取中继账号密码）" : "（正在向电脑同步中继账号密码…若一直如此请重新配对）") + pubLine);
            autoStatusText.setTextColor(C_MINT);
        }
    }

    private long lastAutoSync = 0;
    private long lastEndpointTry = 0;

    /** 保存电脑上报的上游 / 中继端口 / 中继账号密码 / 公网地址 / 上次局域网地址（不修改“远程管理”的配对）。 */
    private void applyAuto(String host, int httpPort, String token, JSONObject info) {
        String up = info.optString("upstream", Prefs.autoUpstream(this));
        int rp = info.optInt("relayPort", Prefs.autoRelayPort(this));
        if (rp < 1 || rp > 65535) rp = Prefs.autoRelayPort(this);
        String nm = info.optString("name", Prefs.autoName(this));
        String ru = info.optString("relayUser", "");
        String rpass = info.optString("relayPass", "");
        Prefs.setAuto(this, host, httpPort, rp, up, nm, token);
        if (ru.length() > 0) Prefs.setAutoRelayAuth(this, ru, rpass);
        Prefs.setAutoPublicHost(this, info.optString("publicHost", Prefs.autoPublicHost(this)));
        if (Util.isPrivateHost(host)) Prefs.setAutoLanHost(this, host);
    }

    /**
     * 异地自动漫游：局域网地址连不上时自动改连电脑的公网地址（域名或 IP）；
     * 从外面回到家、公网地址连不上时自动切回上次的局域网地址。
     * 公网地址由电脑端桥接上报（--public-host / public_host= / frpc.toml 的 serverAddr / 自动检测的公网 IP）。
     */
    private void tryEndpointFallback(String failedHost, int httpPort, String token) {
        if (!token.equals(Prefs.autoToken(this))) return;
        boolean failedIsLan = Util.isPrivateHost(failedHost);
        String cand = failedIsLan ? Prefs.autoPublicHost(this) : Prefs.autoLanHost(this);
        if (cand == null) cand = "";
        cand = cand.trim();
        if (cand.isEmpty() || cand.equals(failedHost)) return;
        if (failedIsLan && Util.isPrivateHost(cand)) return;
        if (!failedIsLan && !Util.isPrivateHost(cand)) return;
        long now = System.currentTimeMillis();
        if (now - lastEndpointTry < 20000) return;
        lastEndpointTry = now;
        JSONObject info = BridgeClient.get(cand + ":" + httpPort, "/api/mobile/info", token);
        if (!info.optBoolean("ok", false)) return;
        applyAuto(cand, httpPort, token, info);
        if (hasRemote()) Prefs.setRemote(this, cand, httpPort, token, info.optString("name", Prefs.remoteName(this)));
        final String msg = failedIsLan ? ("局域网地址连不上，已自动切换到公网地址：" + cand)
                : ("公网地址连不上，已自动切回局域网地址：" + cand);
        // 分流隧道里缓存的是旧地址：自动或手动模式下如正在分流，切完地址后重启隧道让新地址生效
        final boolean vpnWasRunning = NetPenVpnService.running;
        ui.post(new Runnable() {
            public void run() {
                toast(msg);
                if (vpnWasRunning) {
                    stopVpnFlow();
                    ui.postDelayed(new Runnable() { public void run() { launchVpnService(); } }, 900);
                }
                refreshAutoStatus();
                refreshRemoteConnUi();
                lastRemoteRefresh = 0;
                refreshRemote();
            }
        });
    }

    /**
     * 定时向已配对电脑的 /api/mobile/info 同步：当前上游、中继端口、中继账号密码、公网地址。
     * 这样桥接升级（中继开启账号密码认证）、电脑切换加速器、中继端口变化后，手机无需重新配对即可自动跟随。
     */
    private void syncAutoInfo() {
        final String host = Prefs.autoHost(this);
        final String token = Prefs.autoToken(this);
        if (host == null || host.isEmpty() || token == null || token.isEmpty()) return;
        long now = System.currentTimeMillis();
        if (now - lastAutoSync < 15000) return;
        lastAutoSync = now;
        final int httpPort = Prefs.autoHttpPort(this);
        bg.execute(new Runnable() {
            public void run() {
                final JSONObject info = BridgeClient.get(host + ":" + httpPort, "/api/mobile/info", token);
                if (!info.optBoolean("ok", false)) {
                    tryEndpointFallback(host, httpPort, token);
                    return;
                }
                final String up = info.optString("upstream", Prefs.autoUpstream(MainActivity.this));
                int rp = info.optInt("relayPort", Prefs.autoRelayPort(MainActivity.this));
                if (rp < 1 || rp > 65535) rp = Prefs.autoRelayPort(MainActivity.this);
                final String ru = info.optString("relayUser", "");
                final String rpass = info.optString("relayPass", "");
                final String pub = info.optString("publicHost", "");
                boolean changed = !up.equals(Prefs.autoUpstream(MainActivity.this))
                        || rp != Prefs.autoRelayPort(MainActivity.this)
                        || !ru.equals(Prefs.autoRelayUser(MainActivity.this))
                        || !rpass.equals(Prefs.autoRelayPass(MainActivity.this))
                        || !pub.equals(Prefs.autoPublicHost(MainActivity.this));
                applyAuto(host, httpPort, token, info);
                if (changed) {
                    ui.post(new Runnable() {
                        public void run() {
                            // 未配对手动连接时，把刚同步到的公网地址自动填进输入框
                            if (!hasRemote() && remoteIpEdit != null && remoteIpEdit.getText().toString().trim().isEmpty()) {
                                String ph = Prefs.autoPublicHost(MainActivity.this);
                                if (ph != null && !ph.isEmpty()) remoteIpEdit.setText(ph);
                            }
                            refreshAutoStatus();
                            refreshRemoteConnUi();
                        }
                    });
                }
            }
        });
    }

    private void refreshAppsSummary() {
        LinkedHashMap<String, Integer> map = Prefs.appPolicies(this);
        if (map.isEmpty()) {
            appsSummary.setText("未选择任何应用。请点击右上角「选择应用」勾选需要接管的 App。");
            appsSummary.setTextColor(C_AMBER);
            return;
        }
        int proxy = 0, direct = 0, block = 0;
        for (Integer v : map.values()) {
            if (v == RuleEngine.PROXY) proxy++;
            else if (v == RuleEngine.DIRECT) direct++;
            else block++;
        }
        PackageManager pm = getPackageManager();
        StringBuilder sb = new StringBuilder();
        sb.append("已接管 ").append(map.size()).append(" 个应用：走代理 ").append(proxy)
                .append(" · 直连 ").append(direct).append(" · 禁止 ").append(block).append("\n");
        int shown = 0;
        for (Map.Entry<String, Integer> e : map.entrySet()) {
            if (shown >= 6) { sb.append("…"); break; }
            String label = e.getKey();
            try {
                ApplicationInfo ai = pm.getApplicationInfo(e.getKey(), 0);
                label = String.valueOf(pm.getApplicationLabel(ai));
            } catch (Exception ignored) {}
            String p = e.getValue() == RuleEngine.PROXY ? "代理" : e.getValue() == RuleEngine.DIRECT ? "直连" : "禁止";
            sb.append(label).append("（").append(p).append("）");
            shown++;
            if (shown < Math.min(6, map.size())) sb.append("、");
        }
        appsSummary.setText(sb.toString());
        appsSummary.setTextColor(C_MUTED);
    }

    private void refreshLocalUi() {
        boolean run = NetPenVpnService.running;
        Stats st = NetPenVpnService.stats;
        String err = NetPenVpnService.lastError;
        if (vpnSwitch.isChecked() != run) {
            if (!vpnSwitch.isChecked() && run) {
                switchGuard = true; vpnSwitch.setChecked(true); switchGuard = false;
            } else if (vpnSwitch.isChecked() && !run && err != null && !err.isEmpty()) {
                switchGuard = true; vpnSwitch.setChecked(false); switchGuard = false;
            }
        }
        if (run) {
            vpnStateText.setText("运行中");
            vpnStateText.setTextColor(C_MINT);
            vpnInfoText.setText("上游 " + st.upstream + "\n活动连接 " + st.activeConns.get()
                    + " · 代理 " + st.proxyConns.get() + " · 直连 " + st.directConns.get() + " · 拦截 " + st.blockedConns.get()
                    + "\n上行 " + Util.fmtBytes(st.upBytes.get()) + " · 下行 " + Util.fmtBytes(st.downBytes.get())
                    + " · DNS " + st.dnsQueries.get()
                    + (st.lastDomain.isEmpty() ? "" : "\n最近：" + st.lastDomain)
                    + (st.lastError == null || st.lastError.isEmpty() ? "" : "\n异常：" + st.lastError));
        } else {
            vpnStateText.setText("已停止");
            vpnStateText.setTextColor(C_MUTED);
            if (err != null && !err.isEmpty()) {
                vpnErrorText.setText(err);
                vpnErrorText.setVisibility(View.VISIBLE);
            }
        }
        if (err != null && !err.isEmpty() && !err.equals(lastShownError)) {
            lastShownError = err;
            if (!run) {
                vpnErrorText.setText(err);
                vpnErrorText.setVisibility(View.VISIBLE);
            }
        }
        if (err == null || err.isEmpty()) vpnErrorText.setVisibility(View.GONE);
    }
    private String lastShownError = "";

    private void startVpnFlow() {
        NetPenVpnService.lastError = "";
        if (Prefs.tunnelPackages(this).isEmpty()) {
            toast("请先选择要接管的 App");
            switchGuard = true; vpnSwitch.setChecked(false); switchGuard = false;
            return;
        }
        Intent prep = VpnService.prepare(this);
        android.util.Log.i("NetPen", "startVpnFlow prepare=" + prep);
        if (prep != null) {
            startActivityForResult(prep, REQ_VPN);
        } else {
            launchVpnService();
        }
    }

    private void launchVpnService() {
        Intent i = new Intent(this, NetPenVpnService.class);
        i.setAction(NetPenVpnService.ACTION_START);
        startService(i);
        ui.postDelayed(new Runnable() { public void run() { refreshLocalUi(); } }, 800);
    }

    private void stopVpnFlow() {
        Intent i = new Intent(this, NetPenVpnService.class);
        i.setAction(NetPenVpnService.ACTION_STOP);
        startService(i);
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        android.util.Log.i("NetPen", "onActivityResult req=" + requestCode + " res=" + resultCode);
        if (requestCode == REQ_VPN) {
            if (resultCode == RESULT_OK) {
                launchVpnService();
            } else {
                toastLong(describeVpnDenied());
                switchGuard = true; vpnSwitch.setChecked(false); switchGuard = false;
            }
        }
    }

    /** 分析为何拿不到 VPN 授权（Android 同一时间只允许一个 VPN；部分国产 ROM 会拦截第三方应用拉起系统弹窗） */
    private String describeVpnDenied() {
        return "未能获得 VPN 授权。请检查：\n① 系统弹出的“连接请求”对话框是否被直接关掉——荣耀/华为手机请到 设置 → 应用 → 应用启动管理，把「NetPen 手机版」改为手动管理并打开“允许关联启动”；\n② 若手机开启了其他“始终开启的 VPN”（如 Tailscale），请先在 系统设置 → VPN 中关闭（Android 同一时间只能运行一个 VPN）。";
    }

    private void toastLong(final String msg) {
        runOnUiThread(new Runnable() { public void run() { Toast.makeText(MainActivity.this, msg, Toast.LENGTH_LONG).show(); } });
    }

    // ---------- 扫描电脑并配对（本机分流自动上游 / 远程管理共用） ----------
    private void doScanAndPair() {
        toast("正在扫描同一 Wi-Fi 下的电脑…");
        bg.execute(new Runnable() {
            public void run() {
                final List<BridgeClient.Discovered> found = BridgeClient.discover(2800);
                runOnUiThread(new Runnable() {
                    public void run() {
                        if (found.isEmpty()) {
                            new AlertDialog.Builder(MainActivity.this)
                                    .setTitle("没有发现电脑")
                                    .setMessage("请确认：\n1. 电脑上已运行「电脑端\\NetPenMobileBridge.exe」并保持窗口开启\n2. 手机和电脑在同一 Wi-Fi / 热点下\n3. 电脑防火墙已允许该程序\n\n也可以直接在下方“远程管理”里手动填写电脑 IP 再配对。")
                                    .setPositiveButton("知道了", null).show();
                            return;
                        }
                        if (found.size() == 1) {
                            askPairCode(found.get(0));
                        } else {
                            final String[] labels = new String[found.size()];
                            for (int i = 0; i < found.size(); i++) labels[i] = found.get(i).name + "  " + found.get(i).host + ":" + found.get(i).httpPort;
                            new AlertDialog.Builder(MainActivity.this)
                                    .setTitle("选择电脑")
                                    .setItems(labels, new android.content.DialogInterface.OnClickListener() {
                                        public void onClick(android.content.DialogInterface d, int which) { askPairCode(found.get(which)); }
                                    }).show();
                        }
                    }
                });
            }
        });
    }

    private void askPairCode(final BridgeClient.Discovered pc) {
        final EditText codeEdit = edit("电脑窗口里显示的 6 位配对码", "", InputType.TYPE_CLASS_NUMBER);
        new AlertDialog.Builder(this)
                .setTitle("配对 " + pc.name)
                .setMessage("请输入电脑上 NetPen 手机桥接窗口显示的 6 位配对码：")
                .setView(codeEdit)
                .setPositiveButton("配对", new android.content.DialogInterface.OnClickListener() {
                    public void onClick(android.content.DialogInterface d, int w) {
                        doPair(pc.host, pc.httpPort, pc.relayPort, pc.name, codeEdit.getText().toString().trim());
                    }
                })
                .setNegativeButton("取消", null).show();
    }

    private void doPair(final String host, final int httpPort, final int relayPort, final String name, final String code) {
        bg.execute(new Runnable() {
            public void run() {
                String base = host + ":" + httpPort;
                final JSONObject pr = BridgeClient.pair(base, code);
                if (!pr.optBoolean("ok", false)) {
                    final String msg = pr.optString("error", "配对失败");
                    runOnUiThread(new Runnable() { public void run() { toast(msg); } });
                    return;
                }
                final String token = pr.optString("token", "");
                JSONObject info = BridgeClient.get(base, "/api/mobile/info", token);
                // 桥接 v1.1 起：自动获取中继端口与账号密码；v1.2 起：同时获取电脑公网地址（用于异地自动切换与自动填写）
                applyAuto(host, httpPort, token, info);
                Prefs.setRemote(MainActivity.this, host, httpPort, token, name);
                final String up = Prefs.autoUpstream(MainActivity.this);
                final boolean hasRelayAuth = !Prefs.autoRelayUser(MainActivity.this).isEmpty();
                final String pub = Prefs.autoPublicHost(MainActivity.this);
                runOnUiThread(new Runnable() {
                    public void run() {
                        toast("配对成功：" + name + "（上游 " + up + "）"
                                + (hasRelayAuth ? "\n已自动获取中继地址与账号密码" : "")
                                + (pub != null && !pub.isEmpty() ? "\n电脑公网地址：" + pub : ""));
                        refreshAutoStatus();
                        refreshRemoteConnUi();
                        lastRemoteRefresh = 0;
                        refreshRemote();
                    }
                });
            }
        });
    }

    // ---------- 应用选择器 ----------
    private static class AppItem {
        String pkg;
        String label;
        int policy;
    }

    private void showAppPicker() {
        final LinkedHashMap<String, Integer> policies = Prefs.appPolicies(this);
        final List<AppItem> all = loadApps(policies, false);
        final List<AppItem> filtered = new ArrayList<>(all);

        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        root.setPadding(dp(16), dp(8), dp(16), 0);
        final EditText search = edit("搜索应用名称或包名", "", InputType.TYPE_CLASS_TEXT);
        root.addView(search);
        final CheckBox showAll = new CheckBox(this);
        showAll.setText("显示系统/无界面应用（含 adb shell 等）");
        showAll.setTextSize(12);
        showAll.setTextColor(C_MUTED);
        root.addView(showAll);
        TextView hint = text("勾选=接管；右侧按钮切换策略：走代理 → 直连 → 禁止", 11.5f, C_MUTED, false);
        root.addView(hint, topMargin(6));
        final ListView list = new ListView(this);
        LinearLayout.LayoutParams llp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(440));
        llp.topMargin = dp(6);
        root.addView(list, llp);

        final ArrayAdapter<AppItem> adapter = new ArrayAdapter<AppItem>(this, 0, filtered) {
            @Override
            public View getView(int position, View convertView, ViewGroup parent) {
                final AppItem it = getItem(position);
                LinearLayout r = row();
                r.setPadding(dp(4), dp(6), dp(4), dp(6));
                final CheckBox cb = new CheckBox(MainActivity.this);
                cb.setChecked(policies.containsKey(it.pkg));
                cb.setOnCheckedChangeListener(new android.widget.CompoundButton.OnCheckedChangeListener() {
                    public void onCheckedChanged(android.widget.CompoundButton buttonView, boolean isChecked) {
                        if (isChecked) policies.put(it.pkg, RuleEngine.PROXY);
                        else policies.remove(it.pkg);
                        it.policy = policies.containsKey(it.pkg) ? policies.get(it.pkg) : RuleEngine.PROXY;
                        notifyDataSetChanged();
                    }
                });
                r.addView(cb);
                LinearLayout mid = new LinearLayout(MainActivity.this);
                mid.setOrientation(LinearLayout.VERTICAL);
                mid.addView(text(it.label, 14, C_TXT, false));
                TextView pk = text(it.pkg, 10.5f, C_MUTED, false);
                mid.addView(pk);
                LinearLayout.LayoutParams mlp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
                r.addView(mid, mlp);
                final Button pol = smallButton(policyName(it.policy));
                if (policies.containsKey(it.pkg)) {
                    int p = policies.get(it.pkg);
                    pol.setText(policyName(p));
                    pol.setTextColor(p == RuleEngine.PROXY ? C_ACCENT : p == RuleEngine.DIRECT ? C_MINT : C_RED);
                } else {
                    pol.setVisibility(View.GONE);
                }
                pol.setOnClickListener(new View.OnClickListener() {
                    public void onClick(View v) {
                        int cur = policies.containsKey(it.pkg) ? policies.get(it.pkg) : RuleEngine.PROXY;
                        int next = cur == RuleEngine.PROXY ? RuleEngine.DIRECT : cur == RuleEngine.DIRECT ? RuleEngine.BLOCK : RuleEngine.PROXY;
                        policies.put(it.pkg, next);
                        it.policy = next;
                        notifyDataSetChanged();
                    }
                });
                r.addView(pol);
                return r;
            }
        };
        list.setAdapter(adapter);

        final Runnable doFilter = new Runnable() {
            public void run() {
                String q = search.getText().toString().trim().toLowerCase(Locale.US);
                filtered.clear();
                for (AppItem it : all) {
                    if (q.isEmpty() || it.label.toLowerCase(Locale.US).contains(q) || it.pkg.toLowerCase(Locale.US).contains(q)) filtered.add(it);
                }
                adapter.notifyDataSetChanged();
            }
        };
        search.addTextChangedListener(new TextWatcher() {
            public void beforeTextChanged(CharSequence s, int start, int count, int after) {}
            public void onTextChanged(CharSequence s, int start, int before, int count) {}
            public void afterTextChanged(Editable s) { doFilter.run(); }
        });
        showAll.setOnCheckedChangeListener(new android.widget.CompoundButton.OnCheckedChangeListener() {
            public void onCheckedChanged(android.widget.CompoundButton buttonView, boolean isChecked) {
                all.clear();
                all.addAll(loadApps(policies, isChecked));
                doFilter.run();
            }
        });

        new AlertDialog.Builder(this)
                .setTitle("选择要接管的 App")
                .setView(root)
                .setPositiveButton("完成", new android.content.DialogInterface.OnClickListener() {
                    public void onClick(android.content.DialogInterface d, int w) {
                        Prefs.saveAppPolicies(MainActivity.this, policies);
                        refreshAppsSummary();
                        toast("已保存 " + policies.size() + " 个应用");
                    }
                })
                .setNegativeButton("取消", null)
                .show();
    }

    private String policyName(int p) {
        return p == RuleEngine.PROXY ? "走代理" : p == RuleEngine.DIRECT ? "直连" : "禁止";
    }

    private List<AppItem> loadApps(Map<String, Integer> policies, boolean includeAll) {
        List<AppItem> res = new ArrayList<>();
        try {
            PackageManager pm = getPackageManager();
            java.util.HashSet<String> seen = new java.util.HashSet<>();
            if (includeAll) {
                List<ApplicationInfo> apps = pm.getInstalledApplications(0);
                for (ApplicationInfo ai : apps) {
                    String pkg = ai.packageName;
                    if (pkg.equals(getPackageName()) || !seen.add(pkg)) continue;
                    AppItem it = new AppItem();
                    it.pkg = pkg;
                    it.label = String.valueOf(pm.getApplicationLabel(ai));
                    Integer p = policies.get(pkg);
                    it.policy = p == null ? RuleEngine.PROXY : p;
                    res.add(it);
                }
            } else {
                Intent main = new Intent(Intent.ACTION_MAIN, null);
                main.addCategory(Intent.CATEGORY_LAUNCHER);
                List<ResolveInfo> ris = pm.queryIntentActivities(main, 0);
                for (ResolveInfo ri : ris) {
                    String pkg = ri.activityInfo.packageName;
                    if (pkg.equals(getPackageName()) || !seen.add(pkg)) continue;
                    AppItem it = new AppItem();
                    it.pkg = pkg;
                    it.label = String.valueOf(ri.loadLabel(pm));
                    Integer p = policies.get(pkg);
                    it.policy = p == null ? RuleEngine.PROXY : p;
                    res.add(it);
                }
            }
        } catch (Exception ignored) {}
        Collections.sort(res, new Comparator<AppItem>() {
            public int compare(AppItem a, AppItem b) { return a.label.compareToIgnoreCase(b.label); }
        });
        return res;
    }

    // ================= Tab2 远程管理 =================
    private View buildRemoteTab() {
        LinearLayout page = page();

        LinearLayout c0 = card();
        c0.addView(text("电脑 NetPen", 15, C_TXT, true));
        remoteConnText = text("", 12.5f, C_MUTED, false);
        c0.addView(remoteConnText, topMargin(6));

        remoteUnpairedBox = new LinearLayout(this);
        remoteUnpairedBox.setOrientation(LinearLayout.VERTICAL);
        Button scan = button("扫描电脑并配对", true);
        remoteUnpairedBox.addView(scan, topMargin(8));
        scan.setOnClickListener(new View.OnClickListener() {
            public void onClick(View v) { doScanAndPair(); }
        });
        remoteUnpairedBox.addView(text("或手动连接（电脑上报的公网 IP / 域名会自动填入，可改成局域网 IP）：", 12, C_MUTED, false), topMargin(10));
        LinearLayout manualRow = row();
        String prefillHost = Prefs.autoPublicHost(this);
        remoteIpEdit = edit("公网 IP 或域名，如 1.2.3.4 / example.com", prefillHost, InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_URI);
        manualRow.addView(remoteIpEdit, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        remotePortEdit = edit("8788", "8788", InputType.TYPE_CLASS_NUMBER);
        LinearLayout.LayoutParams plp = new LinearLayout.LayoutParams(dp(74), ViewGroup.LayoutParams.WRAP_CONTENT);
        plp.leftMargin = dp(6);
        manualRow.addView(remotePortEdit, plp);
        remoteUnpairedBox.addView(manualRow, topMargin(4));
        Button manualPair = button("配对", false);
        LinearLayout.LayoutParams mplp = new LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        mplp.topMargin = dp(8);
        remoteUnpairedBox.addView(manualPair, mplp);
        manualPair.setOnClickListener(new View.OnClickListener() {
            public void onClick(View v) {
                String h = remoteIpEdit.getText().toString().trim();
                int p = 8788;
                try { p = Integer.parseInt(remotePortEdit.getText().toString().trim()); } catch (Exception ignored) {}
                if (h.isEmpty()) { toast("请填写电脑的公网 IP 或域名"); return; }
                BridgeClient.Discovered pc = new BridgeClient.Discovered();
                pc.host = h; pc.httpPort = p; pc.relayPort = 8789; pc.name = h;
                askPairCode(pc);
            }
        });
        c0.addView(remoteUnpairedBox);

        remotePairedBox = new LinearLayout(this);
        remotePairedBox.setOrientation(LinearLayout.VERTICAL);
        LinearLayout pairedRow = row();
        Button disconnect = smallButton("断开");
        pairedRow.addView(disconnect);
        View sp = new View(this);
        pairedRow.addView(sp, new LinearLayout.LayoutParams(0, 1, 1f));
        Button rescan = smallButton("重新扫描");
        pairedRow.addView(rescan);
        remotePairedBox.addView(pairedRow, topMargin(8));
        disconnect.setOnClickListener(new View.OnClickListener() {
            public void onClick(View v) {
                Prefs.clearRemote(MainActivity.this);
                remoteInfo = null;
                if (remoteIpEdit != null) remoteIpEdit.setText(Prefs.autoPublicHost(MainActivity.this));
                refreshRemoteConnUi();
            }
        });
        rescan.setOnClickListener(new View.OnClickListener() {
            public void onClick(View v) { doScanAndPair(); }
        });
        c0.addView(remotePairedBox);
        page.addView(c0);

        // 服务状态卡片
        LinearLayout c1 = card();
        c1.addView(text("服务状态", 15, C_TXT, true));
        svcStateText = text("—", 14, C_TXT, true);
        c1.addView(svcStateText, topMargin(6));
        svcInfoText = text("", 12.5f, C_MUTED, false);
        c1.addView(svcInfoText, topMargin(4));
        LinearLayout btnRow1 = row();
        Button bStart = smallButton("启动服务"), bStop = smallButton("停止服务");
        LinearLayout.LayoutParams halfLp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        btnRow1.addView(bStart, halfLp);
        LinearLayout.LayoutParams halfLp2 = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        halfLp2.leftMargin = dp(8);
        btnRow1.addView(bStop, halfLp2);
        c1.addView(btnRow1, topMargin(8));
        LinearLayout btnRow2 = row();
        Button bFix = smallButton("修复网络"), bUn = smallButton("卸载服务");
        LinearLayout.LayoutParams halfLp3 = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        LinearLayout.LayoutParams halfLp4 = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        halfLp4.leftMargin = dp(8);
        btnRow2.addView(bFix, halfLp3);
        btnRow2.addView(bUn, halfLp4);
        c1.addView(btnRow2, topMargin(6));
        svcFeedback = text("", 12, C_MUTED, false);
        c1.addView(svcFeedback, topMargin(6));
        bStart.setOnClickListener(new View.OnClickListener() { public void onClick(View v) { doServiceAction("start", false); } });
        bStop.setOnClickListener(new View.OnClickListener() { public void onClick(View v) { doServiceAction("stop", true); } });
        bFix.setOnClickListener(new View.OnClickListener() { public void onClick(View v) { doServiceAction("netfix", true); } });
        bUn.setOnClickListener(new View.OnClickListener() { public void onClick(View v) { doServiceAction("uninstall", true); } });
        page.addView(c1);

        // 加速器卡片
        LinearLayout c2 = card();
        c2.addView(text("上游加速器（电脑本机）", 15, C_TXT, true));
        c2.addView(text("点击「设为上游」会通过 NetPen 的“安装/更新服务”写入新的上游 SOCKS5。", 11.5f, C_MUTED, false), topMargin(4));
        accelContainer = new LinearLayout(this);
        accelContainer.setOrientation(LinearLayout.VERTICAL);
        c2.addView(accelContainer, topMargin(6));
        page.addView(c2);

        // 电脑端规则
        LinearLayout c3 = card();
        c3.addView(text("分流规则（电脑端）", 15, C_TXT, true));
        remoteRulesEdit = edit("", "", InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_MULTI_LINE | InputType.TYPE_TEXT_FLAG_NO_SUGGESTIONS);
        remoteRulesEdit.setTypeface(Typeface.MONOSPACE);
        remoteRulesEdit.setTextSize(12);
        remoteRulesEdit.setMinLines(6);
        remoteRulesEdit.setGravity(Gravity.TOP | Gravity.START);
        remoteRulesEdit.setHorizontallyScrolling(false);
        c3.addView(remoteRulesEdit, topMargin(8));
        remoteRulesFeedback = text("", 12, C_MUTED, false);
        c3.addView(remoteRulesFeedback, topMargin(4));
        LinearLayout rr = row();
        Button rLoad = smallButton("重新读取"), rSave = button("保存并应用", true);
        rr.addView(rLoad); rr.addView(rSave);
        c3.addView(rr, topMargin(6));
        rLoad.setOnClickListener(new View.OnClickListener() { public void onClick(View v) { loadRemoteRules(true); } });
        rSave.setOnClickListener(new View.OnClickListener() { public void onClick(View v) { saveRemoteRules(); } });
        page.addView(c3);

        // 进程统计
        LinearLayout c4 = card();
        c4.addView(text("进程统计", 15, C_TXT, true));
        remoteStatsText = text("连接后显示", 12, C_MUTED, false);
        remoteStatsText.setTypeface(Typeface.MONOSPACE);
        c4.addView(remoteStatsText, topMargin(6));
        page.addView(c4);

        // 日志
        LinearLayout c5 = card();
        LinearLayout h5 = row();
        h5.addView(text("服务日志（最近 200 行）", 15, C_TXT, true), new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
        Button logRefresh = smallButton("刷新");
        h5.addView(logRefresh);
        c5.addView(h5);
        remoteLogText = text("连接后显示", 11.5f, C_MUTED, false);
        remoteLogText.setTypeface(Typeface.MONOSPACE);
        c5.addView(remoteLogText, topMargin(6));
        logRefresh.setOnClickListener(new View.OnClickListener() { public void onClick(View v) { loadRemoteLog(); } });
        page.addView(c5);

        return page;
    }

    private boolean hasRemote() {
        String h = Prefs.remoteHost(this);
        return h != null && !h.isEmpty() && !Prefs.remoteToken(this).isEmpty();
    }

    private String remoteBase() {
        return Prefs.remoteHost(this) + ":" + Prefs.remotePort(this);
    }

    private void refreshRemoteConnUi() {
        boolean paired = hasRemote();
        remotePairedBox.setVisibility(paired ? View.VISIBLE : View.GONE);
        remoteUnpairedBox.setVisibility(paired ? View.GONE : View.VISIBLE);
        if (paired) {
            String pub = Prefs.autoPublicHost(this);
            String extra = "";
            if (pub != null && !pub.isEmpty()) {
                extra = "\n公网地址：" + pub + (pub.equals(Prefs.remoteHost(this)) ? "（当前使用中）" : "（异地连不上时自动切换；断开后也会自动填入）");
            }
            remoteConnText.setText("已连接 " + Prefs.remoteName(this) + "（" + remoteBase() + "）" + extra);
            remoteConnText.setTextColor(C_MINT);
        } else {
            remoteConnText.setText("未连接电脑。请在电脑上运行「电脑端\\NetPenMobileBridge.exe」，然后扫描并输入配对码。");
            remoteConnText.setTextColor(C_MUTED);
        }
    }

    private void refreshRemote() {
        if (!hasRemote() || remoteBusy) return;
        remoteBusy = true;
        final String base = remoteBase();
        final String token = Prefs.remoteToken(this);
        bg2.execute(new Runnable() {
            public void run() {
                final JSONObject status = BridgeClient.get(base, "/api/status", token);
                final JSONObject info = BridgeClient.get(base, "/api/mobile/info", token);
                final JSONObject stats = BridgeClient.get(base, "/api/stats", token);
                runOnUiThread(new Runnable() {
                    public void run() {
                        remoteBusy = false;
                        applyRemoteStatus(status, info);
                        applyRemoteStats(stats);
                    }
                });
            }
        });
    }

    private void applyRemoteStatus(JSONObject status, JSONObject info) {
        if (!status.optBoolean("ok", false) && !info.optBoolean("ok", false)) {
            svcStateText.setText("无法连接");
            svcStateText.setTextColor(C_RED);
            svcInfoText.setText(status.optString("error", "请确认电脑桥接窗口仍开启"));
            return;
        }
        remoteInfo = info;
        String state = status.optString("service", "");
        String label;
        if ("Running".equals(state)) label = "服务运行中";
        else if ("Stopped".equals(state)) label = "服务已停止";
        else if ("NotInstalled".equals(state)) label = "服务未安装";
        else if ("Offline".equals(state)) label = "离线模式";
        else if (state.endsWith("Pending")) label = "状态切换中…";
        else label = state.isEmpty() ? "状态未知" : state;
        svcStateText.setText(label);
        svcStateText.setTextColor("Running".equals(state) ? C_MINT : C_AMBER);
        String up = info.optString("upstream", "—");
        boolean upListen = info.optBoolean("upstreamListening", false);
        svcInfoText.setText("控制通道：" + (status.optBoolean("pipe", false) ? "已连接" : "未连接")
                + "   当前上游：" + up + (upListen ? "（监听中）" : "（未监听）")
                + "\n规则文件：" + status.optString("rulesPath", "—")
                + "\n手机中继：电脑 " + info.optInt("relayPort", 8789) + " 端口 → 上游 " + up
                + (info.optBoolean("relayAuth", false) ? "（账号密码认证，已自动获取）" : ""));
        updateAccelerators(info);
    }

    private void updateAccelerators(JSONObject info) {
        JSONArray arr = info.optJSONArray("accelerators");
        if (arr == null) return;
        String key = arr.toString();
        if (key.equals(lastAccelJson)) return;
        lastAccelJson = key;
        accelContainer.removeAllViews();
        String curUp = info.optString("upstream", "");
        for (int i = 0; i < arr.length(); i++) {
            JSONObject a = arr.optJSONObject(i);
            if (a == null) continue;
            final String socks = "127.0.0.1:" + a.optInt("port", 0);
            LinearLayout r = row();
            r.setPadding(0, dp(6), 0, dp(6));
            LinearLayout col = new LinearLayout(this);
            col.setOrientation(LinearLayout.VERTICAL);
            col.addView(text(a.optString("name", "") + "  ·  127.0.0.1:" + a.optInt("port", 0), 13.5f, C_TXT, false));
            boolean listening = a.optBoolean("listening", false);
            boolean running = a.optBoolean("running", false);
            col.addView(text((running ? "进程运行中" : "未发现进程") + " · " + (listening ? "端口监听中" : "端口未监听"), 11.5f, listening ? C_MINT : C_MUTED, false));
            r.addView(col, new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f));
            boolean isCurrent = curUp.equals(socks) && listening;
            Button b = smallButton(isCurrent ? "当前上游" : "设为上游");
            b.setEnabled(!isCurrent);
            b.setOnClickListener(new View.OnClickListener() {
                public void onClick(View v) { switchUpstream(socks); }
            });
            r.addView(b);
            accelContainer.addView(r);
        }
    }

    private void switchUpstream(final String socks) {
        if (!hasRemote()) return;
        svcFeedback.setText("正在切换到 " + socks + " …");
        svcFeedback.setTextColor(C_AMBER);
        final String base = remoteBase();
        final String token = Prefs.remoteToken(this);
        bg2.execute(new Runnable() {
            public void run() {
                JSONObject body = new JSONObject();
                try { body.put("socks", socks); } catch (Exception ignored) {}
                final JSONObject r = BridgeClient.postJson(base, "/api/mobile/upstream", token, body);
                runOnUiThread(new Runnable() {
                    public void run() {
                        String msg = r.optString("message", r.optString("error", r.optBoolean("ok", false) ? "已更新" : "操作失败"));
                        svcFeedback.setText(msg);
                        svcFeedback.setTextColor(r.optBoolean("ok", false) ? C_MINT : C_RED);
                        lastAccelJson = "";
                        lastRemoteRefresh = 0;
                        refreshRemote();
                    }
                });
            }
        });
    }

    private void doServiceAction(final String action, boolean confirm) {
        if (!hasRemote()) return;
        if (confirm) {
            String msg = action.equals("uninstall") ? "将停止并卸载电脑上的 NetPenRelay 服务，规则文件会保留。确定继续？"
                    : action.equals("stop") ? "停止服务会中断电脑当前转发，确定继续？"
                    : action.equals("netfix") ? "会临时停止电脑服务并重新获取 DHCP 地址，确定继续？" : "确定继续？";
            new AlertDialog.Builder(this).setTitle("确认").setMessage(msg)
                    .setPositiveButton("确定", new android.content.DialogInterface.OnClickListener() {
                        public void onClick(android.content.DialogInterface d, int w) { doServiceAction(action, false); }
                    }).setNegativeButton("取消", null).show();
            return;
        }
        svcFeedback.setText("正在处理…");
        svcFeedback.setTextColor(C_AMBER);
        final String base = remoteBase();
        final String token = Prefs.remoteToken(this);
        bg2.execute(new Runnable() {
            public void run() {
                final JSONObject r = BridgeClient.postJson(base, "/api/service/" + action, token, new JSONObject());
                runOnUiThread(new Runnable() {
                    public void run() {
                        String msg = r.optString("message", r.optString("error", r.optBoolean("ok", false) ? "操作已完成" : "未能完成操作"));
                        svcFeedback.setText(msg);
                        svcFeedback.setTextColor(r.optBoolean("ok", false) ? C_MINT : C_RED);
                        lastAccelJson = "";
                        lastRemoteRefresh = 0;
                        refreshRemote();
                    }
                });
            }
        });
    }

    private void loadRemoteRules(final boolean overwrite) {
        if (!hasRemote()) return;
        final String base = remoteBase();
        final String token = Prefs.remoteToken(this);
        remoteRulesFeedback.setText("正在读取规则…");
        remoteRulesFeedback.setTextColor(C_MUTED);
        bg2.execute(new Runnable() {
            public void run() {
                final JSONObject r = BridgeClient.get(base, "/api/rules", token);
                runOnUiThread(new Runnable() {
                    public void run() {
                        if (!r.optBoolean("ok", false)) {
                            remoteRulesFeedback.setText(r.optString("error", "读取失败"));
                            remoteRulesFeedback.setTextColor(C_RED);
                            return;
                        }
                        String content = r.optString("content", "");
                        remoteRulesRevision = r.optString("revision", "");
                        remoteRulesDisk = content;
                        remoteRulesEdit.setText(content);
                        lastRemoteRulesLoad = System.currentTimeMillis();
                        remoteRulesFeedback.setText("已读取 " + r.optString("path", "") + "（" + content.split("\n").length + " 行）");
                        remoteRulesFeedback.setTextColor(C_MINT);
                    }
                });
            }
        });
    }

    private void saveRemoteRules() {
        if (!hasRemote()) return;
        final String value = remoteRulesEdit.getText().toString();
        final String base = remoteBase();
        final String token = Prefs.remoteToken(this);
        remoteRulesFeedback.setText("正在保存并应用…");
        remoteRulesFeedback.setTextColor(C_AMBER);
        bg2.execute(new Runnable() {
            public void run() {
                JSONObject cur = BridgeClient.get(base, "/api/rules", token);
                if (!cur.optBoolean("ok", false)) {
                    final String err = cur.optString("error", "读取当前规则失败");
                    runOnUiThread(new Runnable() { public void run() {
                        remoteRulesFeedback.setText(err); remoteRulesFeedback.setTextColor(C_RED); } });
                    return;
                }
                if (!cur.optString("content", "").equals(remoteRulesDisk)) {
                    runOnUiThread(new Runnable() { public void run() {
                        remoteRulesFeedback.setText("电脑上的规则已被修改，请先点「重新读取」再编辑");
                        remoteRulesFeedback.setTextColor(C_RED); } });
                    return;
                }
                final JSONObject r = BridgeClient.postRaw(base, "/api/rules", token, value, cur.optString("revision", ""));
                runOnUiThread(new Runnable() {
                    public void run() {
                        boolean ok = r.optBoolean("saved", false) || r.optBoolean("ok", false);
                        String msg;
                        if (ok) {
                            remoteRulesDisk = value;
                            remoteRulesRevision = "";
                            if (!r.optBoolean("ok", true)) {
                                msg = "文件已保存，重载失败：" + r.optString("error", r.optString("reload", ""));
                                remoteRulesFeedback.setTextColor(C_AMBER);
                            } else if (r.has("applied") && !r.optBoolean("applied", true)) {
                                msg = r.optString("reload", "文件已保存");
                                remoteRulesFeedback.setTextColor(C_AMBER);
                            } else {
                                msg = "规则已保存并应用";
                                remoteRulesFeedback.setTextColor(C_MINT);
                            }
                        } else {
                            msg = r.optString("error", "保存失败");
                            remoteRulesFeedback.setTextColor(C_RED);
                        }
                        remoteRulesFeedback.setText(msg);
                    }
                });
            }
        });
    }

    private void applyRemoteStats(JSONObject stats) {
        if (stats == null || !stats.has("processes")) {
            remoteStatsText.setText(stats != null && stats.has("error") ? stats.optString("error") : "暂无实时数据");
            return;
        }
        JSONArray arr = stats.optJSONArray("processes");
        if (arr == null) return;
        List<JSONObject> list = new ArrayList<>();
        long totalUp = 0, totalDown = 0;
        int active = 0;
        for (int i = 0; i < arr.length(); i++) {
            JSONObject p = arr.optJSONObject(i);
            if (p == null) continue;
            long up = p.optLong("upBytes", 0), down = p.optLong("downBytes", 0);
            totalUp += up; totalDown += down; active += p.optInt("activeConns", 0);
            if (p.optLong("tcpPkts", 0) > 0 || p.optInt("activeConns", 0) > 0) list.add(p);
        }
        Collections.sort(list, new Comparator<JSONObject>() {
            public int compare(JSONObject a, JSONObject b) {
                long x = a.optLong("proxiedPkts", 0) * 2 + a.optLong("blockedPkts", 0) * 2 + a.optLong("tcpPkts", 0);
                long y = b.optLong("proxiedPkts", 0) * 2 + b.optLong("blockedPkts", 0) * 2 + b.optLong("tcpPkts", 0);
                return Long.compare(y, x);
            }
        });
        StringBuilder sb = new StringBuilder();
        sb.append("进程 ").append(list.size()).append(" · 活动连接 ").append(active)
                .append(" · 上行 ").append(Util.fmtBytes(totalUp)).append(" · 下行 ").append(Util.fmtBytes(totalDown)).append("\n");
        int n = Math.min(list.size(), 30);
        for (int i = 0; i < n; i++) {
            JSONObject p = list.get(i);
            sb.append(p.optString("exe", "?")).append("\n  代理 ").append(p.optLong("proxiedPkts", 0))
                    .append(" · 拦截 ").append(p.optLong("blockedPkts", 0))
                    .append(" · 活动 ").append(p.optInt("activeConns", 0))
                    .append(" · ↑").append(Util.fmtBytes(p.optLong("upBytes", 0)))
                    .append(" ↓").append(Util.fmtBytes(p.optLong("downBytes", 0))).append("\n");
        }
        remoteStatsText.setText(sb.toString());
        remoteStatsText.setTextColor(C_TXT);
    }

    private void loadRemoteLog() {
        if (!hasRemote()) return;
        final String base = remoteBase();
        final String token = Prefs.remoteToken(this);
        remoteLogText.setText("正在读取日志…");
        bg2.execute(new Runnable() {
            public void run() {
                final JSONObject r = BridgeClient.get(base, "/api/log?tail=200", token);
                runOnUiThread(new Runnable() {
                    public void run() {
                        if (!r.optBoolean("ok", false)) {
                            remoteLogText.setText(r.optString("error", "读取失败"));
                            return;
                        }
                        remoteLogText.setText(r.optString("content", "暂无日志"));
                    }
                });
            }
        });
    }

    // ================= Tab3 设置/关于 =================
    private View buildSettingsTab() {
        LinearLayout page = page();

        LinearLayout c1 = card();
        c1.addView(text("NetPen 手机版", 16, C_TXT, true));
        c1.addView(text("版本 1.0.0（配套 NetPen 1.3.5）\n\n把 NetPen 的能力带到安卓手机：\n· 本机分流：按 App / 域名把手机流量经 SOCKS5 代理转发，其余流量直连\n· 远程管理：在手机上查看并控制电脑上的 NetPen 服务、规则、日志和加速器", 13, C_MUTED, false), topMargin(6));
        page.addView(c1);

        LinearLayout c2 = card();
        c2.addView(text("使用步骤", 15, C_TXT, true));
        c2.addView(text("一、本机分流（用手机自己的代理）\n1. 「本机分流」→「代理上游」选择手动 SOCKS5，填写手机能访问的代理地址与端口。\n2. 点「接管的应用」选择需要走代理的 App，并把策略设为“走代理”。\n3. 打开顶部开关，在系统弹窗中允许 VPN。\n\n二、本机分流（借用电脑加速器）\n1. 电脑上运行「NetPen-手机版\\电脑端\\NetPenMobileBridge.exe」，记下窗口里的 6 位配对码。\n2. 手机与电脑连同一 Wi-Fi / 电脑热点。\n3. 「代理上游」选择“自动（电脑 NetPen）”，点「扫描电脑并配对」输入配对码。\n4. 打开分流开关即可：手机流量 → 电脑中继 → 电脑上的加速器。\n\n三、远程管理电脑 NetPen\n1. 同样先扫描并配对电脑。\n2. 在「远程管理」里可启停/修复/卸载服务、切换上游加速器、编辑电脑分流规则、查看进程统计和日志。", 12.5f, C_MUTED, false), topMargin(8));
        page.addView(c2);

        LinearLayout c3 = card();
        c3.addView(text("说明与限制", 15, C_TXT, true));
        c3.addView(text("· 本机分流基于安卓 VpnService（仅 IPv4 TCP 与 DNS），不需要 root。\n· 走代理策略下：TCP 与 DNS 走 SOCKS5；非 DNS 的 UDP（如 QUIC）会被丢弃，应用会自动回退到 TCP。\n· 直连策略下：TCP 直连，UDP 也会直接放行。\n· 局域网/私有地址始终直连，不经过代理。\n· 电脑端桥接程序（v1.1 起）：HTTP 8788（配对/管理，需 6 位配对码与令牌，配对码连错 5 次锁定 5 分钟）、SOCKS5 中继 8789（强制账号密码认证，配对后自动获取，无需手输）、发现 8790（仅局域网）。\n· 若手机扫描不到电脑，请检查 Windows 防火墙是否允许 NetPenMobileBridge.exe 的专用/公用网络访问。", 12.5f, C_MUTED, false), topMargin(6));
        page.addView(c3);

        LinearLayout c4 = card();
        c4.addView(text("常见问题", 15, C_TXT, true));
        c4.addView(text("问：为什么打开开关后有些 App 上不了网？\n答：只有“接管的应用”会进 VPN；如果该 App 设为“走代理”，需要上游 SOCKS5 可用。可先在电脑上用「远程管理」确认上游端口处于监听状态。\n\n问：要手动填写 SOCKS5 地址或中继账号密码吗？\n答：不用。配对成功后 App 自动向电脑获取中继地址（8789）与账号密码；电脑上切换加速器、重启桥接后会自动同步。\n\n问：手机和电脑不在同一 Wi-Fi？\n答：① 异地借用电脑加速器：按电脑端《异地使用与安全暴露.md》把桥接安全暴露到公网（frp 或路由器端口转发，只暴露 8788/8789；中继已强制账号密码），然后在「远程管理」里填公网地址:8788 并输入配对码即可，中继地址与账号密码仍自动获取。② 仅远程管理或手机手动 SOCKS5：也可用 Tailscale 等组网；但安卓同时只能开一个 VPN，NetPen 分流与 Tailscale 不能并存。", 12.5f, C_MUTED, false), topMargin(6));
        page.addView(c4);

        return page;
    }

    // ================= 权限回调 =================
    @Override
    public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] grantResults) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults);
    }
}