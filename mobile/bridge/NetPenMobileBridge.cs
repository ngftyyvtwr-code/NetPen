// NetPen Mobile Bridge - 给 NetPen 手机版提供局域网接口
//  - HTTP 8788 : 手机 App 的远程管理/配对接口（带配对令牌；配对接口有失败限流），转发到本机 NetPenUI 127.0.0.1:8787
//  - TCP  8789 : SOCKS5 中继（强制 RFC1929 用户名密码认证），把手机的分流流量透明转发到 NetPen 当前上游（如 127.0.0.1:7897）
//  - UDP  8790 : 局域网发现，手机 App 广播后回复桥接地址
// 中继账号密码首次运行随机生成并保存在 %ProgramData%\NetPen\mobile-bridge.json，控制台窗口会显示，
// 配对成功后通过 /api/mobile/info 自动下发给手机 App（也可用 --relay-user / --relay-pass 指定）。
// 纯 .NET Framework 4.x，无需管理员权限（仅监听端口；首次可能需要在防火墙提示中允许）。
using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Net;
using System.Net.Sockets;
using System.Security.Cryptography;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading;
using Microsoft.Win32;

namespace NetPenMobile
{
    static class Program
    {
        static int httpPort = 8788;
        static int relayPort = 8789;
        static int discPort = 8790;
        static int uiPort = 8787;
        static string upstreamOverride = "";
        static volatile string currentUpstream = "127.0.0.1:7897";
        static string token = "";
        static string relayUser = "";
        static string relayPass = "";
        static string relayUserArg = "";
        static string relayPassArg = "";
        static string publicHostOverride = "";   // --public-host 指定的公网地址（域名或 IP）
        static string configPublicHost = "";     // mobile-bridge.json 里的 public_host=
        static volatile string publicHost = "";  // 最终生效的公网地址：手机异地时自动使用 host:8788 / host:8789
        static string publicHostSource = "";
        static bool publicHostAuto = false;      // 是否来自“自动检测公网 IP”（需要定时刷新）
        static string pairCode = "";
        static string configPath = "";
        static string bridgeLogPath = "";
        static bool verbose = false;
        const string DiscoveryMagic = "NETPEN_MOBILE_DISCOVER";
        const int PairMaxFails = 5;
        const int PairLockMinutes = 5;
        const int RelayMaxFails = 15;
        const int RelayLockSeconds = 120;   // 中继锁定时间要短：手机端轮换密码后 15 秒内会自动同步，锁定太长会误伤

        class AttemptWindow { public int fails; public DateTime first; public DateTime lockedUntil; }
        static readonly Dictionary<string, AttemptWindow> httpFails = new Dictionary<string, AttemptWindow>();
        static readonly object httpFailsLock = new object();
        static readonly Dictionary<string, AttemptWindow> relayFails = new Dictionary<string, AttemptWindow>();
        static readonly object relayFailsLock = new object();

        class Accelerator
        {
            public string key;
            public string name;
            public int port;
            public string[] procs;
            public Accelerator(string k, string n, int p, params string[] ps) { key = k; name = n; port = p; procs = ps; }
        }

        static readonly Accelerator[] Accelerators = new Accelerator[] {
            new Accelerator("ziyoumao", "自由猫", 7897, "ziyoumao", "ziyoumaocore", "ziyoumaohelperservice"),
            new Accelerator("tyty", "Tyty", 9674, "tyty", "mihomo", "mihomo-alpha", "mihomo-party-run"),
            new Accelerator("v2rayn", "v2rayN", 10808, "v2rayn", "v2ray", "xray"),
            new Accelerator("clashverge", "Clash Verge", 7897, "clash-verge", "verge-mihomo", "clash-verge-service"),
            new Accelerator("clashwin", "Clash for Windows", 7890, "clash for windows", "clash-win64"),
            new Accelerator("mihomoparty", "Mihomo Party", 7890, "mihomo-party", "mihomo-party-run"),
            new Accelerator("flclash", "FlClash", 7890, "flclash", "flclashhelper"),
            new Accelerator("nekoray", "NekoRay", 2080, "nekoray", "nekoray_core", "nekobox", "nekobox_core"),
            new Accelerator("shadowsocks", "Shadowsocks", 1080, "shadowsocks", "sslocal"),
        };

        static void Log(string msg)
        {
            string line = "[" + DateTime.Now.ToString("HH:mm:ss") + "] " + msg;
            Console.WriteLine(line);
            try { if (bridgeLogPath != "") File.AppendAllText(bridgeLogPath, line + "\r\n", Encoding.UTF8); } catch { }
        }

        static int Main(string[] args)
        {
            try { Console.OutputEncoding = Encoding.UTF8; } catch { }
            try { ServicePointManager.SecurityProtocol = (SecurityProtocolType)3072 | (SecurityProtocolType)768; } catch { }   // 允许 TLS 1.2（自动检测公网 IP 用）
            for (int i = 0; i < args.Length; i++)
            {
                string a = args[i];
                if (a == "--http-port" && i + 1 < args.Length) int.TryParse(args[++i], out httpPort);
                else if (a == "--relay-port" && i + 1 < args.Length) int.TryParse(args[++i], out relayPort);
                else if (a == "--discover-port" && i + 1 < args.Length) int.TryParse(args[++i], out discPort);
                else if (a == "--ui-port" && i + 1 < args.Length) int.TryParse(args[++i], out uiPort);
                else if (a == "--upstream" && i + 1 < args.Length) upstreamOverride = args[++i];
                else if (a == "--relay-user" && i + 1 < args.Length) relayUserArg = args[++i];
                else if (a == "--relay-pass" && i + 1 < args.Length) relayPassArg = args[++i];
                else if (a == "--public-host" && i + 1 < args.Length) publicHostOverride = args[++i].Trim();
                else if (a == "--verbose") verbose = true;
            }

            string dir = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.CommonApplicationData), "NetPen");
            try { Directory.CreateDirectory(dir); }
            catch { dir = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "NetPen"); Directory.CreateDirectory(dir); }
            configPath = Path.Combine(dir, "mobile-bridge.json");
            bridgeLogPath = Path.Combine(dir, "mobile-bridge.log");

            LoadConfig();
            currentUpstream = ReadServiceUpstream();

            // 单实例检查：若 8788 已被占用，说明桥接已经在运行（例如被后台/隐藏启动）。
            // 此时不要再打印一个新的“配对码”（那个码不会生效），直接告诉用户去哪里看真正在运行的窗口。
            try
            {
                TcpListener probe = new TcpListener(IPAddress.Any, httpPort);
                probe.Start();
                probe.Stop();
            }
            catch
            {
                Console.WriteLine();
                Console.WriteLine("  NetPen 手机桥接已经在运行（端口 " + httpPort + " 被占用），本次不再重复启动。");
                Console.WriteLine("  查看配对码：");
                Console.WriteLine("  ① 如果已经有一个黑色「NetPen 手机桥接」窗口在任务栏里，配对码就显示在那个窗口第一屏；");
                Console.WriteLine("  ② 也可以双击本目录的「查看配对码.cmd」直接读出当前配对码；");
                Console.WriteLine("  ③ 想重新开一个带窗口的桥接：Ctrl+Shift+Esc 打开任务管理器 → 结束 NetPenMobileBridge.exe → 再双击「启动手机桥接.cmd」。");
                Console.WriteLine();
                return 2;
            }

            ResolvePublicHost();

            Console.Title = "NetPen 手机桥接";
            Console.WriteLine();
            Console.WriteLine("  NetPen 手机版 · 电脑端桥接 " + version(uiPort));
            Console.WriteLine("  ------------------------------------------------");
            Console.WriteLine("  手机配对码 :  " + pairCode);
            Console.WriteLine("  中继账号   :  " + relayUser);
            Console.WriteLine("  中继密码   :  " + relayPass + "   （配对成功后自动下发给手机，无需手输）");
            List<string> ips = LocalIPv4();
            for (int i = 0; i < ips.Count; i++)
            {
                Console.WriteLine("  手机连接地址:  " + ips[i] + ":" + httpPort);
                Console.WriteLine("  分流中继地址:  " + ips[i] + ":" + relayPort + "  （SOCKS5，需上方账号密码）");
            }
            if (ips.Count == 0) Console.WriteLine("  未找到局域网 IPv4 地址");
            if (publicHost != "")
                Console.WriteLine("  公网地址   :  " + publicHost + "  （" + publicHostSource + "；异地时手机自动使用该地址的 8788/8789，端口需映射为同号）");
            else
                Console.WriteLine("  公网地址   :  未识别（异地使用可加启动参数 --public-host 域名或IP，或在 mobile-bridge.json 写 public_host=）");
            Console.WriteLine("  当前上游   :  " + currentUpstream);
            Console.WriteLine("  ------------------------------------------------");
            Console.WriteLine("  在手机 NetPen 的「远程管理」或「本机分流-自动」里扫描并输入上面的配对码。");
            Console.WriteLine("  中继强制账号密码认证：配对后手机自动获取，本窗口不要截图外发。");
            Console.WriteLine("  保持此窗口开启；关闭窗口后手机将无法管理电脑或借用电脑上游。");
            Console.WriteLine();

            Thread r = new Thread(delegate() { UpstreamRefreshLoop(); }); r.IsBackground = true; r.Start();
            Thread ph = new Thread(delegate() { PublicHostRefreshLoop(); }); ph.IsBackground = true; ph.Start();
            StartThread("HTTP", HttpLoop);
            StartThread("Relay", RelayLoop);
            StartThread("Discover", DiscoveryLoop);
            Log("桥接服务已启动，配对码 " + pairCode + "，上游 " + currentUpstream);
            Thread.Sleep(Timeout.Infinite);
            return 0;
        }

        static string version(int uiPortUnused) { return "v1.2"; }

        static void StartThread(string name, ThreadStart fn)
        {
            Thread t = new Thread(fn); t.IsBackground = true; t.Name = name; t.Start();
        }

        // ---------------- 配置 ----------------
        static void LoadConfig()
        {
            token = "";
            relayUser = "";
            relayPass = "";
            configPublicHost = "";
            try
            {
                if (File.Exists(configPath))
                {
                    string[] lines = File.ReadAllLines(configPath, Encoding.UTF8);
                    for (int i = 0; i < lines.Length; i++)
                    {
                        string l = lines[i].Trim();
                        if (l.StartsWith("token=")) token = l.Substring(6).Trim();
                        else if (l.StartsWith("relay_user=")) relayUser = l.Substring(11).Trim();
                        else if (l.StartsWith("relay_pass=")) relayPass = l.Substring(11).Trim();
                        else if (l.StartsWith("public_host=")) configPublicHost = l.Substring(12).Trim();
                    }
                }
            }
            catch { }
            if (relayUserArg != "") relayUser = relayUserArg.Trim();
            if (relayPassArg != "") relayPass = relayPassArg;
            if (relayUser.Length == 0) relayUser = "netpen";
            if (relayPass.Length < 8) relayPass = RandomHex(10);
            if (relayUser.Length > 255) relayUser = relayUser.Substring(0, 255);
            if (relayPass.Length > 255) relayPass = relayPass.Substring(0, 255);
            if (token.Length < 16) token = RandomHex(16);
            SaveConfig();
            pairCode = RandomDigits(6);
        }

        static void SaveConfig()
        {
            try
            {
                File.WriteAllText(configPath,
                    "token=" + token + "\r\nrelay_user=" + relayUser + "\r\nrelay_pass=" + relayPass +
                    (configPublicHost != "" ? "\r\npublic_host=" + configPublicHost : "") + "\r\n", Encoding.UTF8);
            }
            catch { }
        }

        // ---------------- 公网地址（供手机异地时自动填写/自动切换） ----------------
        // 识别顺序：启动参数 --public-host  >  mobile-bridge.json 的 public_host=  >  frpc.toml/frpc.ini 的 serverAddr  >  自动检测公网 IP
        static void ResolvePublicHost()
        {
            publicHostAuto = false;
            if (publicHostOverride != "")
            {
                publicHost = CleanHost(publicHostOverride);
                publicHostSource = "启动参数 --public-host";
                return;
            }
            if (configPublicHost != "")
            {
                publicHost = CleanHost(configPublicHost);
                publicHostSource = "配置文件 public_host";
                return;
            }
            string frp = ReadFrpcServerAddr();
            if (frp != "")
            {
                publicHost = CleanHost(frp);
                publicHostSource = "frpc 配置的 serverAddr";
                return;
            }
            string ip = DetectPublicIp();
            if (ip != "")
            {
                publicHost = ip;
                publicHostSource = "自动检测的公网 IP";
                publicHostAuto = true;
                return;
            }
            publicHost = "";
            publicHostSource = "";
        }

        static string CleanHost(string h)
        {
            if (h == null) return "";
            h = h.Trim();
            if (h.StartsWith("http://")) h = h.Substring(7);
            if (h.StartsWith("https://")) h = h.Substring(8);
            int slash = h.IndexOf('/');
            if (slash >= 0) h = h.Substring(0, slash);
            return h.Trim();
        }

        static bool IsPlaceholderHost(string h)
        {
            if (h == null) return true;
            h = h.Trim().ToLowerInvariant();
            if (h.Length < 3) return true;
            if (h == "1.2.3.4" || h == "x.x.x.x" || h == "example.com" || h == "your-server-ip") return true;
            if (h.IndexOf("请换成") >= 0 || h.IndexOf("你的") >= 0) return true;
            return false;
        }

        /** 读取电脑上 frp 客户端配置里的 serverAddr / server_addr（frp 用户的公网入口就是它）。 */
        static string ReadFrpcServerAddr()
        {
            try
            {
                string dir = AppDomain.CurrentDomain.BaseDirectory;
                string[] cands = new string[] {
                    Path.Combine(dir, "frpc.toml"), Path.Combine(dir, "frp示例", "frpc.toml"), Path.Combine(dir, "..", "frp示例", "frpc.toml"),
                    Path.Combine(dir, "frpc.ini"), Path.Combine(dir, "frp示例", "frpc.ini"), Path.Combine(dir, "..", "frp示例", "frpc.ini"),
                };
                for (int i = 0; i < cands.Length; i++)
                {
                    string p = cands[i];
                    if (!File.Exists(p)) continue;
                    string text = File.ReadAllText(p, Encoding.UTF8);
                    Match m = Regex.Match(text, "(?m)^\\s*serverAddr\\s*=\\s*[\"']([^\"']+)[\"']");
                    if (!m.Success) m = Regex.Match(text, "(?m)^\\s*server_addr\\s*=\\s*([^\\s#;]+)");
                    if (m.Success && !IsPlaceholderHost(m.Groups[1].Value)) return m.Groups[1].Value.Trim();
                }
            }
            catch { }
            return "";
        }

        /** 通过外部查 IP 服务获取电脑出口公网 IPv4（适用于路由器端口转发；frp 场景请用 --public-host / public_host= / frpc.toml）。 */
        static string DetectPublicIp()
        {
            string[] urls = new string[] { "https://api.ipify.org", "https://ipv4.icanhazip.com", "https://myip.ipip.net/" };
            for (int i = 0; i < urls.Length; i++)
            {
                try
                {
                    HttpWebRequest w = (HttpWebRequest)WebRequest.Create(urls[i]);
                    w.Method = "GET";
                    w.Timeout = 2500;
                    w.ReadWriteTimeout = 2500;
                    w.KeepAlive = false;
                    w.Proxy = null;
                    w.UserAgent = "NetPenMobileBridge/1.2";
                    using (HttpWebResponse resp = (HttpWebResponse)w.GetResponse())
                    using (StreamReader sr = new StreamReader(resp.GetResponseStream(), Encoding.UTF8))
                    {
                        string body = sr.ReadToEnd();
                        Match m = Regex.Match(body, "\\b(\\d{1,3}(?:\\.\\d{1,3}){3})\\b");
                        if (!m.Success) continue;
                        string ip = m.Groups[1].Value;
                        IPAddress parsed;
                        if (!IPAddress.TryParse(ip, out parsed)) continue;
                        if (ip.StartsWith("10.") || ip.StartsWith("127.") || ip.StartsWith("192.168.") || ip.StartsWith("169.254.") || ip.StartsWith("0.")) continue;
                        return ip;
                    }
                }
                catch { }
            }
            return "";
        }

        static void PublicHostRefreshLoop()
        {
            while (true)
            {
                Thread.Sleep(300000);
                if (!publicHostAuto) continue;
                try
                {
                    string ip = DetectPublicIp();
                    if (ip != "" && ip != publicHost)
                    {
                        publicHost = ip;
                        Log("检测到公网 IP 变化: " + ip);
                    }
                }
                catch { }
            }
        }

        static string RandomHex(int bytes)
        {
            byte[] b = new byte[bytes];
            using (RandomNumberGenerator rng = RandomNumberGenerator.Create()) rng.GetBytes(b);
            StringBuilder sb = new StringBuilder();
            for (int i = 0; i < b.Length; i++) sb.Append(b[i].ToString("x2"));
            return sb.ToString();
        }

        static string RandomDigits(int n)
        {
            byte[] b = new byte[n];
            using (RandomNumberGenerator rng = RandomNumberGenerator.Create()) rng.GetBytes(b);
            StringBuilder sb = new StringBuilder();
            for (int i = 0; i < n; i++) sb.Append((char)('0' + (b[i] % 10)));
            return sb.ToString();
        }

        /** 常量时间比较，避免通过响应时间猜测配对码/密码。 */
        static bool FixedTimeEquals(string a, string b)
        {
            if (a == null) a = "";
            if (b == null) b = "";
            byte[] x = Encoding.UTF8.GetBytes(a);
            byte[] y = Encoding.UTF8.GetBytes(b);
            int diff = x.Length ^ y.Length;
            int n = Math.Max(x.Length, y.Length);
            for (int i = 0; i < n; i++)
            {
                byte xb = i < x.Length ? x[i] : (byte)0;
                byte yb = i < y.Length ? y[i] : (byte)0;
                diff |= xb ^ yb;
            }
            return diff == 0;
        }

        static bool ThrottleLocked(Dictionary<string, AttemptWindow> map, object gate, string key, out int waitSec)
        {
            lock (gate)
            {
                AttemptWindow w;
                if (map.TryGetValue(key, out w) && w.lockedUntil > DateTime.UtcNow)
                {
                    waitSec = (int)Math.Ceiling((w.lockedUntil - DateTime.UtcNow).TotalSeconds);
                    return true;
                }
            }
            waitSec = 0;
            return false;
        }

        static void ThrottleFail(Dictionary<string, AttemptWindow> map, object gate, string key, int maxFails, TimeSpan lockDuration)
        {
            lock (gate)
            {
                AttemptWindow w;
                if (!map.TryGetValue(key, out w) || DateTime.UtcNow - w.first > lockDuration)
                {
                    w = new AttemptWindow(); w.first = DateTime.UtcNow; map[key] = w;
                }
                w.fails++;
                if (w.fails >= maxFails)
                {
                    w.lockedUntil = DateTime.UtcNow.Add(lockDuration);
                    w.fails = 0;
                    w.first = DateTime.UtcNow;
                }
                if (map.Count > 512) map.Clear();
            }
        }

        static void ThrottleOk(Dictionary<string, AttemptWindow> map, object gate, string key)
        {
            lock (gate) { map.Remove(key); }
        }

        static List<string> LocalIPv4()
        {
            List<string> res = new List<string>();
            try
            {
                IPAddress[] addrs = Dns.GetHostAddresses(Dns.GetHostName());
                for (int i = 0; i < addrs.Length; i++)
                {
                    if (addrs[i].AddressFamily != AddressFamily.InterNetwork) continue;
                    string s = addrs[i].ToString();
                    if (s.StartsWith("127.") || s.StartsWith("169.254.")) continue;
                    if (!res.Contains(s)) res.Add(s);
                }
            }
            catch { }
            if (res.Count == 0) res.Add("127.0.0.1");
            return res;
        }

        // ---------------- 上游解析 ----------------
        static string ReadServiceUpstream()
        {
            if (upstreamOverride != "") return upstreamOverride.Trim();
            try
            {
                using (RegistryKey k = Registry.LocalMachine.OpenSubKey(@"SYSTEM\CurrentControlSet\Services\NetPenRelay"))
                {
                    if (k != null)
                    {
                        string img = k.GetValue("ImagePath") as string;
                        if (img != null)
                        {
                            Match m = Regex.Match(img, "--socks5\\s+\"?([^\\s\"]+)\"?");
                            if (m.Success && m.Groups[1].Value.IndexOf(':') > 0) return m.Groups[1].Value;
                        }
                    }
                }
            }
            catch { }
            return "127.0.0.1:7897";
        }

        static void UpstreamRefreshLoop()
        {
            while (true)
            {
                try
                {
                    string u = ReadServiceUpstream();
                    if (u != currentUpstream)
                    {
                        currentUpstream = u;
                        Log("检测到 NetPen 上游已变化: " + u);
                    }
                }
                catch { }
                Thread.Sleep(2000);
            }
        }

        static bool PortOpen(string host, int port, int timeoutMs)
        {
            try
            {
                using (TcpClient c = new TcpClient())
                {
                    IAsyncResult ar = c.BeginConnect(host, port, null, null);
                    if (!ar.AsyncWaitHandle.WaitOne(timeoutMs)) return false;
                    c.EndConnect(ar);
                    return true;
                }
            }
            catch { return false; }
        }

        static bool ProcessRunning(string[] names)
        {
            for (int i = 0; i < names.Length; i++)
            {
                try
                {
                    Process[] ps = Process.GetProcessesByName(names[i]);
                    bool found = ps.Length > 0;
                    for (int j = 0; j < ps.Length; j++) { try { ps[j].Dispose(); } catch { } }
                    if (found) return true;
                }
                catch { }
            }
            return false;
        }

        // ---------------- JSON 小工具 ----------------
        static string JsonEscape(string s)
        {
            if (s == null) return "";
            StringBuilder sb = new StringBuilder();
            for (int i = 0; i < s.Length; i++)
            {
                char c = s[i];
                if (c == '"') sb.Append("\\\"");
                else if (c == '\\') sb.Append("\\\\");
                else if (c == '\n') sb.Append("\\n");
                else if (c == '\r') sb.Append("\\r");
                else if (c == '\t') sb.Append("\\t");
                else if (c < 32) sb.Append("\\u" + ((int)c).ToString("x4"));
                else sb.Append(c);
            }
            return sb.ToString();
        }

        static string JsonStringField(string json, string key)
        {
            if (json == null) return "";
            Match m = Regex.Match(json, "\"" + Regex.Escape(key) + "\"\\s*:\\s*\"((?:\\\\.|[^\"\\\\])*)\"");
            if (!m.Success) return "";
            return Regex.Unescape(m.Groups[1].Value);
        }

        // ---------------- HTTP 服务 ----------------
        static void HttpLoop()
        {
            TcpListener l = null;
            try
            {
                l = new TcpListener(IPAddress.Any, httpPort);
                l.Start();
                Log("HTTP 接口已监听 0.0.0.0:" + httpPort);
            }
            catch (Exception ex)
            {
                Log("HTTP 端口 " + httpPort + " 监听失败: " + ex.Message);
                return;
            }
            while (true)
            {
                try
                {
                    TcpClient c = l.AcceptTcpClient();
                    Thread t = new Thread(delegate() { HandleHttp(c); });
                    t.IsBackground = true;
                    t.Start();
                }
                catch (Exception ex) { Log("HTTP accept 异常: " + ex.Message); Thread.Sleep(200); }
            }
        }

        class HttpReq
        {
            public string method = "";
            public string path = "";
            public Dictionary<string, string> headers = new Dictionary<string, string>(StringComparer.OrdinalIgnoreCase);
            public byte[] body = new byte[0];
        }

        static byte[] ReadExact(Stream s, int len)
        {
            byte[] buf = new byte[len];
            int off = 0;
            while (off < len)
            {
                int n = s.Read(buf, off, len - off);
                if (n <= 0) break;
                off += n;
            }
            if (off == len) return buf;
            byte[] res = new byte[off];
            Array.Copy(buf, res, off);
            return res;
        }

        static HttpReq ReadRequest(Stream s)
        {
            MemoryStream ms = new MemoryStream();
            int state = 0;
            byte[] one = new byte[1];
            while (ms.Length < 65536)
            {
                int n = s.Read(one, 0, 1);
                if (n <= 0) break;
                ms.WriteByte(one[0]);
                if (one[0] == '\r') { if (state == 0 || state == 2) state++; else state = 1; }
                else if (one[0] == '\n') { if (state == 1 || state == 3) state++; else state = 0; if (state == 4) break; }
                else state = 0;
            }
            byte[] raw = ms.ToArray();
            string text = Encoding.ASCII.GetString(raw);
            int sep = text.IndexOf("\r\n\r\n");
            if (sep < 0) return null;
            string head = text.Substring(0, sep);
            string[] lines = head.Split(new string[] { "\r\n" }, StringSplitOptions.None);
            if (lines.Length == 0) return null;
            string[] first = lines[0].Split(' ');
            if (first.Length < 2) return null;
            HttpReq req = new HttpReq();
            req.method = first[0].ToUpperInvariant();
            req.path = first[1];
            for (int i = 1; i < lines.Length; i++)
            {
                int idx = lines[i].IndexOf(':');
                if (idx > 0) req.headers[lines[i].Substring(0, idx).Trim()] = lines[i].Substring(idx + 1).Trim();
            }
            int cl = 0;
            string clv;
            if (req.headers.TryGetValue("Content-Length", out clv)) int.TryParse(clv, out cl);
            if (cl > 8 * 1024 * 1024) cl = 8 * 1024 * 1024;
            if (cl > 0) req.body = ReadExact(s, cl);
            return req;
        }

        static void SendResponse(Stream s, int status, string statusText, string contentType, string body, bool headOnly)
        {
            byte[] b = Encoding.UTF8.GetBytes(body == null ? "" : body);
            StringBuilder sb = new StringBuilder();
            sb.Append("HTTP/1.1 ").Append(status).Append(' ').Append(statusText).Append("\r\n");
            sb.Append("Content-Type: ").Append(contentType).Append("\r\n");
            sb.Append("Content-Length: ").Append(b.Length).Append("\r\n");
            sb.Append("Cache-Control: no-store\r\n");
            sb.Append("Access-Control-Allow-Origin: *\r\n");
            sb.Append("Access-Control-Allow-Headers: Content-Type, X-NetPen-Token, X-NetPen-Revision\r\n");
            sb.Append("Access-Control-Allow-Methods: GET, POST, OPTIONS\r\n");
            sb.Append("Connection: close\r\n\r\n");
            byte[] h = Encoding.ASCII.GetBytes(sb.ToString());
            try
            {
                s.Write(h, 0, h.Length);
                if (!headOnly) s.Write(b, 0, b.Length);
                s.Flush();
            }
            catch { }
        }

        static void HandleHttp(TcpClient c)
        {
            try
            {
                c.ReceiveTimeout = 15000;
                c.SendTimeout = 15000;
                NetworkStream s = c.GetStream();
                HttpReq req = ReadRequest(s);
                if (req == null) { c.Close(); return; }
                string pathOnly = req.path;
                int q = pathOnly.IndexOf('?');
                if (q >= 0) pathOnly = pathOnly.Substring(0, q);

                if (req.method == "OPTIONS")
                {
                    SendResponse(s, 204, "No Content", "text/plain; charset=utf-8", "", false);
                    c.Close(); return;
                }
                if (pathOnly == "/api/mobile/ping")
                {
                    SendResponse(s, 200, "OK", "application/json; charset=utf-8",
                        "{\"ok\":true,\"netpen\":\"mobile-bridge\",\"version\":\"1.3.5\",\"bridge\":\"1.2\",\"relayAuth\":true,\"publicHost\":\"" + JsonEscape(publicHost) + "\",\"name\":\"" + JsonEscape(Environment.MachineName) + "\"}", false);
                    c.Close(); return;
                }
                if (pathOnly == "/api/mobile/pair" && req.method == "POST")
                {
                    string rip = "?";
                    try { rip = ((IPEndPoint)c.Client.RemoteEndPoint).Address.ToString(); } catch { }
                    int waitSec;
                    if (ThrottleLocked(httpFails, httpFailsLock, rip, out waitSec))
                    {
                        Log("配对接口限流：已暂时拒绝 " + rip + "（还需约 " + ((waitSec + 59) / 60) + " 分钟）");
                        SendResponse(s, 429, "Too Many Requests", "application/json; charset=utf-8",
                            "{\"ok\":false,\"error\":\"配对码错误次数过多，已暂时锁定，请约 " + ((waitSec + 59) / 60) + " 分钟后再试（或重启电脑端桥接刷新配对码）\"}", false);
                        c.Close(); return;
                    }
                    string bodyText = Encoding.UTF8.GetString(req.body);
                    string code = JsonStringField(bodyText, "code");
                    if (FixedTimeEquals(code, pairCode))
                    {
                        ThrottleOk(httpFails, httpFailsLock, rip);
                        Log("手机配对成功（" + rip + "）");
                        SendResponse(s, 200, "OK", "application/json; charset=utf-8",
                            "{\"ok\":true,\"token\":\"" + token + "\"}", false);
                    }
                    else
                    {
                        ThrottleFail(httpFails, httpFailsLock, rip, PairMaxFails, TimeSpan.FromMinutes(PairLockMinutes));
                        Log("配对码错误（" + rip + "）");
                        SendResponse(s, 403, "Forbidden", "application/json; charset=utf-8",
                            "{\"ok\":false,\"error\":\"配对码不正确，请查看电脑上桥接窗口显示的 6 位配对码\"}", false);
                    }
                    c.Close(); return;
                }
                if (pathOnly == "/")
                {
                    string html = "<!doctype html><meta charset=utf-8><meta name=viewport content=\"width=device-width\"><title>NetPen 手机桥接</title>" +
                        "<body style=\"font-family:sans-serif;padding:24px;line-height:1.7\"><h2>NetPen 手机桥接已运行</h2>" +
                        "<p>请在手机上打开「NetPen 手机版」App，在“远程管理”中扫描并输入电脑窗口显示的 6 位配对码。</p>" +
                        "<p>当前上游：" + JsonEscape(currentUpstream) + "</p></body>";
                    SendResponse(s, 200, "OK", "text/html; charset=utf-8", html, req.method == "HEAD");
                    c.Close(); return;
                }

                // 以下接口需要配对令牌
                string tk;
                if (!req.headers.TryGetValue("X-NetPen-Token", out tk) || tk != token)
                {
                    SendResponse(s, 401, "Unauthorized", "application/json; charset=utf-8",
                        "{\"ok\":false,\"error\":\"未配对或配对已失效，请在 App 中重新扫描电脑并输入配对码\"}", false);
                    c.Close(); return;
                }

                if (pathOnly == "/api/mobile/info" && req.method == "GET")
                {
                    SendResponse(s, 200, "OK", "application/json; charset=utf-8", BuildInfoJson(), false);
                    c.Close(); return;
                }
                if (pathOnly == "/api/mobile/upstream" && req.method == "POST")
                {
                    HandleUpstreamSwitch(s, req);
                    c.Close(); return;
                }
                // 其余 /api/* 原样反向代理到本机 NetPenUI
                ForwardToUi(s, req, req.method == "HEAD");
                c.Close();
            }
            catch (Exception ex)
            {
                try { Log("HTTP 处理异常: " + ex.Message); } catch { }
                try { c.Close(); } catch { }
            }
        }

        static string BuildInfoJson()
        {
            bool upListen = PortOpen("127.0.0.1", ParsePort(currentUpstream), 250);
            StringBuilder sb = new StringBuilder();
            sb.Append("{\"ok\":true,\"version\":\"1.3.5\",\"name\":\"").Append(JsonEscape(Environment.MachineName)).Append("\"");
            sb.Append(",\"upstream\":\"").Append(JsonEscape(currentUpstream)).Append("\"");
            sb.Append(",\"upstreamListening\":").Append(upListen ? "true" : "false");
            sb.Append(",\"relayPort\":").Append(relayPort);
            sb.Append(",\"httpPort\":").Append(httpPort);
            sb.Append(",\"relayAuth\":true");
            sb.Append(",\"relayUser\":\"").Append(JsonEscape(relayUser)).Append("\"");
            sb.Append(",\"relayPass\":\"").Append(JsonEscape(relayPass)).Append("\"");
            sb.Append(",\"publicHost\":\"").Append(JsonEscape(publicHost)).Append("\"");
            sb.Append(",\"publicHostSource\":\"").Append(JsonEscape(publicHostSource)).Append("\"");
            sb.Append(",\"accelerators\":[");
            for (int i = 0; i < Accelerators.Length; i++)
            {
                Accelerator a = Accelerators[i];
                bool listen = PortOpen("127.0.0.1", a.port, 150);
                bool run = ProcessRunning(a.procs);
                if (i > 0) sb.Append(',');
                sb.Append("{\"key\":\"").Append(a.key).Append("\",\"name\":\"").Append(JsonEscape(a.name)).Append("\"");
                sb.Append(",\"port\":").Append(a.port);
                sb.Append(",\"listening\":").Append(listen ? "true" : "false");
                sb.Append(",\"running\":").Append(run ? "true" : "false");
                sb.Append('}');
            }
            sb.Append("]}");
            return sb.ToString();
        }

        static int ParsePort(string hostPort)
        {
            try
            {
                int i = hostPort.LastIndexOf(':');
                if (i > 0) return int.Parse(hostPort.Substring(i + 1).Trim(), CultureInfo.InvariantCulture);
            }
            catch { }
            return 0;
        }

        static void HandleUpstreamSwitch(Stream s, HttpReq req)
        {
            string bodyText = Encoding.UTF8.GetString(req.body);
            string socks = JsonStringField(bodyText, "socks").Trim();
            string user = JsonStringField(bodyText, "user").Trim();
            string pass = JsonStringField(bodyText, "pass");
            Match m = Regex.Match(socks, "^([^\\s\"\\/\\\\]+):(\\d{1,5})$");
            if (!m.Success || ParsePort(socks) < 1 || ParsePort(socks) > 65535)
            {
                SendResponse(s, 400, "Bad Request", "application/json; charset=utf-8",
                    "{\"ok\":false,\"error\":\"上游地址格式应为 主机:端口，例如 127.0.0.1:7897\"}", false);
                return;
            }
            // 通过 NetPenUI 的安装/更新服务接口写入新上游（与桌面端“安装/更新服务”一致）
            string installBody = "{\"socks\":\"" + JsonEscape(socks) + "\",\"user\":\"" + JsonEscape(user) + "\",\"pass\":\"" + JsonEscape(pass) + "\"}";
            HttpResult r = CallUi("POST", "/api/service/install", installBody, "");
            SendResponse(s, r.status, r.status == 200 ? "OK" : "Error", "application/json; charset=utf-8", r.body, false);
        }

        class HttpResult { public int status; public string body; }

        static HttpResult CallUi(string method, string path, string body, string revision)
        {
            HttpResult res = new HttpResult(); res.status = 502; res.body = "{\"ok\":false,\"error\":\"NetPen 控制台（NetPenUI.exe）未运行，请先启动 NetPen 桌面端\"}";
            try
            {
                HttpWebRequest w = (HttpWebRequest)WebRequest.Create("http://127.0.0.1:" + uiPort + path);
                w.Method = method;
                w.Timeout = 90000;
                w.ReadWriteTimeout = 90000;
                w.KeepAlive = false;
                w.Proxy = null;
                if (revision != null && revision != "") w.Headers["X-NetPen-Revision"] = revision;
                if (body != null)
                {
                    byte[] bb = Encoding.UTF8.GetBytes(body);
                    w.ContentType = "application/json; charset=utf-8";
                    w.ContentLength = bb.Length;
                    using (Stream rs = w.GetRequestStream()) rs.Write(bb, 0, bb.Length);
                }
                HttpWebResponse resp = (HttpWebResponse)w.GetResponse();
                res.status = (int)resp.StatusCode;
                using (Stream rs = resp.GetResponseStream())
                using (StreamReader sr = new StreamReader(rs, Encoding.UTF8))
                    res.body = sr.ReadToEnd();
                resp.Close();
            }
            catch (WebException we)
            {
                HttpWebResponse er = we.Response as HttpWebResponse;
                if (er != null)
                {
                    res.status = (int)er.StatusCode;
                    try
                    {
                        using (Stream rs = er.GetResponseStream())
                        using (StreamReader sr = new StreamReader(rs, Encoding.UTF8))
                            res.body = sr.ReadToEnd();
                    }
                    catch { }
                    er.Close();
                }
            }
            catch (Exception ex)
            {
                res.body = "{\"ok\":false,\"error\":\"" + JsonEscape("连接 NetPen 控制台失败：" + ex.Message) + "\"}";
            }
            return res;
        }

        static void ForwardToUi(Stream s, HttpReq req, bool headOnly)
        {
            string rev = "";
            req.headers.TryGetValue("X-NetPen-Revision", out rev);
            string body = null;
            if (req.method == "POST" || req.method == "PUT") body = Encoding.UTF8.GetString(req.body);
            HttpResult r = CallUi(req.method, req.path, body, rev);
            SendResponse(s, r.status, r.status == 200 ? "OK" : "Error", "application/json; charset=utf-8", r.body, headOnly);
        }

        // ---------------- SOCKS5 TCP 中继 ----------------
        static void RelayLoop()
        {
            TcpListener l = null;
            try
            {
                l = new TcpListener(IPAddress.Any, relayPort);
                l.Start();
                Log("SOCKS5 中继已监听 0.0.0.0:" + relayPort + " -> " + currentUpstream + "（强制用户名密码认证，账号 " + relayUser + "）");
            }
            catch (Exception ex)
            {
                Log("中继端口 " + relayPort + " 监听失败: " + ex.Message);
                return;
            }
            while (true)
            {
                try
                {
                    TcpClient c = l.AcceptTcpClient();
                    Thread t = new Thread(delegate() { HandleRelay(c); });
                    t.IsBackground = true;
                    t.Start();
                }
                catch (Exception ex) { Log("中继 accept 异常: " + ex.Message); Thread.Sleep(200); }
            }
        }

        static void CloseQuietly(TcpClient c)
        {
            try { if (c != null) c.Close(); } catch { }
        }

        /** 向客户端回一个 SOCKS5 应答（REP 为错误码，绑定地址填 0.0.0.0:0）。 */
        static void SendSocksReply(NetworkStream s, int rep)
        {
            try
            {
                byte[] b = new byte[] { 0x05, (byte)rep, 0x00, 0x01, 0, 0, 0, 0, 0, 0 };
                s.Write(b, 0, b.Length); s.Flush();
            }
            catch { }
        }

        static string DescribeSocksDest(int atyp, byte[] addr, byte[] portB)
        {
            int p = ((portB[0] & 0xFF) << 8) | (portB[1] & 0xFF);
            try
            {
                if (atyp == 0x03) return Encoding.UTF8.GetString(addr) + ":" + p;
                return new IPAddress(addr) + ":" + p;
            }
            catch { return "?:" + p; }
        }

        static void HandleRelay(TcpClient client)
        {
            TcpClient upstream = null;
            try
            {
                string rip = "?";
                try { rip = ((IPEndPoint)client.Client.RemoteEndPoint).Address.ToString(); } catch { }
                client.NoDelay = true;
                client.ReceiveTimeout = 10000;
                client.SendTimeout = 10000;
                NetworkStream cs = client.GetStream();

                int waitSec;
                // 注意：不能在读取凭据前就按 IP 拒绝——否则电脑更换中继密码后，手机在同步到新密码前用旧密码重试几次就会被锁死。
                // 锁定只用于放慢失败尝试：凭据正确一律放行，失败且处于锁定期的连接会被延迟后再拒绝。

                // ---- SOCKS5 方法协商（RFC1928）：只接受 0x02 用户名密码 ----
                int ver = cs.ReadByte();
                if (ver != 0x05) { CloseQuietly(client); return; }
                int nm = cs.ReadByte();
                if (nm <= 0) { CloseQuietly(client); return; }
                byte[] methods = ReadExact(cs, nm);
                bool offersAuth = false;
                for (int i = 0; i < methods.Length; i++) if (methods[i] == 0x02) offersAuth = true;
                if (!offersAuth)
                {
                    cs.Write(new byte[] { 0x05, 0xFF }, 0, 2); cs.Flush();
                    ThrottleFail(relayFails, relayFailsLock, rip, RelayMaxFails, TimeSpan.FromSeconds(RelayLockSeconds));
                    Log("中继拒绝未提供账号密码认证的连接（" + rip + "）");
                    CloseQuietly(client); return;
                }
                cs.Write(new byte[] { 0x05, 0x02 }, 0, 2); cs.Flush();

                // ---- 用户名/密码子协商（RFC1929）----
                int aver = cs.ReadByte();           // 子协商版本，应为 0x01
                if (aver != 0x01) { CloseQuietly(client); return; }
                int ulen = cs.ReadByte();           // 用户名长度
                if (ulen <= 0) { CloseQuietly(client); return; }
                byte[] ub = ReadExact(cs, ulen);
                int plen = cs.ReadByte();           // 密码长度
                if (plen < 0) { CloseQuietly(client); return; }
                byte[] pb = plen > 0 ? ReadExact(cs, plen) : new byte[0];
                string u = Encoding.UTF8.GetString(ub);
                string p = Encoding.UTF8.GetString(pb);
                bool authOk = ub.Length == ulen && pb.Length == plen && FixedTimeEquals(u, relayUser) & FixedTimeEquals(p, relayPass);
                if (!authOk)
                {
                    bool locked = ThrottleLocked(relayFails, relayFailsLock, rip, out waitSec);
                    ThrottleFail(relayFails, relayFailsLock, rip, RelayMaxFails, TimeSpan.FromSeconds(RelayLockSeconds));
                    if (locked) Thread.Sleep(2000);
                    cs.Write(new byte[] { 0x01, 0x01 }, 0, 2); cs.Flush();
                    Log("中继认证失败（" + rip + "，尝试账号 " + (u.Length > 40 ? u.Substring(0, 40) : u) + "）");
                    CloseQuietly(client); return;
                }
                cs.Write(new byte[] { 0x01, 0x00 }, 0, 2); cs.Flush();
                ThrottleOk(relayFails, relayFailsLock, rip);

                // ---- 认证通过：自己读取客户端的 SOCKS5 CONNECT 请求，再以“无认证”方式转发给电脑本机上游 ----
                // （必须由桥接自己完成一次请求/应答，不能把客户端原始字节直接管道过去：
                //   部分加速器的 SOCKS5 端口不能容忍请求与载荷被一起流水线发送。）
                int rv = cs.ReadByte();
                if (rv != 0x05) { CloseQuietly(client); return; }
                int cmd = cs.ReadByte();
                int rsv = cs.ReadByte();
                int atyp = cs.ReadByte();
                if (cmd != 0x01 || rsv != 0x00 || (atyp != 0x01 && atyp != 0x03 && atyp != 0x04))
                {
                    SendSocksReply(cs, 0x07);   // 仅支持 CONNECT
                    CloseQuietly(client); return;
                }
                int alen;
                if (atyp == 0x01) alen = 4;
                else if (atyp == 0x04) alen = 16;
                else { alen = cs.ReadByte(); if (alen <= 0) { CloseQuietly(client); return; } }
                byte[] addr = ReadExact(cs, alen);
                byte[] portB = ReadExact(cs, 2);
                if (addr.Length != alen || portB.Length != 2) { CloseQuietly(client); return; }
                MemoryStream rq = new MemoryStream();
                rq.WriteByte(0x05); rq.WriteByte(0x01); rq.WriteByte(0x00); rq.WriteByte((byte)atyp);
                if (atyp == 0x03) rq.WriteByte((byte)alen);
                rq.Write(addr, 0, addr.Length); rq.Write(portB, 0, 2);
                string destDesc = DescribeSocksDest(atyp, addr, portB);

                string up = currentUpstream;
                int idx = up.LastIndexOf(':');
                string host = idx > 0 ? up.Substring(0, idx) : "127.0.0.1";
                int port = ParsePort(up);
                upstream = new TcpClient();
                IAsyncResult ar = upstream.BeginConnect(host, port, null, null);
                if (port <= 0 || !ar.AsyncWaitHandle.WaitOne(4000))
                {
                    SendSocksReply(cs, 0x05);
                    if (verbose) Log("中继连接上游失败（" + up + "），目标 " + destDesc);
                    CloseQuietly(upstream); CloseQuietly(client); return;
                }
                upstream.EndConnect(ar);
                upstream.NoDelay = true;
                upstream.ReceiveTimeout = 8000;
                NetworkStream us = upstream.GetStream();
                // 上游（本机加速器）的无认证握手
                us.Write(new byte[] { 0x05, 0x01, 0x00 }, 0, 3); us.Flush();
                byte[] um = ReadExact(us, 2);
                if (um.Length != 2 || um[0] != 0x05 || um[1] != 0x00)
                {
                    SendSocksReply(cs, 0x01);
                    if (verbose) Log("上游 " + up + " 不接受无认证 SOCKS5（" + destDesc + "）");
                    CloseQuietly(upstream); CloseQuietly(client); return;
                }
                byte[] reqBytes = rq.ToArray();
                us.Write(reqBytes, 0, reqBytes.Length); us.Flush();
                byte[] h4 = ReadExact(us, 4);
                if (h4.Length != 4 || h4[0] != 0x05)
                {
                    SendSocksReply(cs, 0x01);
                    if (verbose) Log("上游 " + up + " 无应答（" + destDesc + "）");
                    CloseQuietly(upstream); CloseQuietly(client); return;
                }
                int uatyp = h4[3];
                byte[] tail = new byte[0];
                if (uatyp == 0x01) tail = ReadExact(us, 6);
                else if (uatyp == 0x04) tail = ReadExact(us, 18);
                else if (uatyp == 0x03)
                {
                    byte[] lb = ReadExact(us, 1);
                    int ll = lb.Length == 1 ? lb[0] : 0;
                    byte[] rest = ReadExact(us, ll + 2);
                    tail = new byte[1 + rest.Length];
                    if (lb.Length == 1) tail[0] = lb[0];
                    Array.Copy(rest, 0, tail, 1, rest.Length);
                }
                cs.Write(h4, 0, 4); cs.Write(tail, 0, tail.Length); cs.Flush();
                if (h4[1] != 0x00)
                {
                    if (verbose) Log("上游拒绝连接 " + destDesc + "（rep=" + (h4[1] & 0xFF) + "）");
                    CloseQuietly(upstream); CloseQuietly(client); return;
                }
                if (verbose) Log("中继会话开始（" + rip + " → " + destDesc + "）");
                upstream.ReceiveTimeout = 0;
                client.ReceiveTimeout = 0;          // 长连接，握手完成后取消读超时
                Thread t = new Thread(delegate() { Pump(us, cs, "上游→手机"); }); t.IsBackground = true; t.Start();
                Pump(cs, us, "手机→上游");
                try { upstream.Close(); } catch { }
                try { client.Close(); } catch { }
            }
            catch
            {
                try { if (upstream != null) upstream.Close(); } catch { }
                try { client.Close(); } catch { }
            }
        }

        static void Pump(NetworkStream from, NetworkStream to, string tag)
        {
            byte[] buf = new byte[16384];
            long total = 0;
            try
            {
                while (true)
                {
                    int n = from.Read(buf, 0, buf.Length);
                    if (n <= 0)
                    {
                        if (verbose) Log("中继转发[" + tag + "] 对端关闭，已转发 " + total + " 字节");
                        break;
                    }
                    to.Write(buf, 0, n);
                    total += n;
                }
            }
            catch (Exception ex)
            {
                // 正常断开时另一端关闭 socket 会让阻塞读抛异常，不记为错误
                bool normalClose = ex is ObjectDisposedException || ex.Message.IndexOf("WSACancelBlockingCall", StringComparison.Ordinal) >= 0;
                if (verbose && !normalClose) Log("中继转发[" + tag + "] 异常，已转发 " + total + " 字节: " + ex.Message);
            }
            try { to.Close(); } catch { }
        }

        // ---------------- 局域网发现 ----------------
        static void DiscoveryLoop()
        {
            UdpClient udp = null;
            try
            {
                udp = new UdpClient();
                udp.Client.SetSocketOption(SocketOptionLevel.Socket, SocketOptionName.ReuseAddress, true);
                udp.Client.Bind(new IPEndPoint(IPAddress.Any, discPort));
                Log("发现服务已监听 UDP " + discPort);
            }
            catch (Exception ex)
            {
                Log("发现端口 " + discPort + " 监听失败: " + ex.Message);
                return;
            }
            while (true)
            {
                try
                {
                    IPEndPoint ep = new IPEndPoint(IPAddress.Any, 0);
                    byte[] data = udp.Receive(ref ep);
                    string text = Encoding.ASCII.GetString(data);
                    if (text.IndexOf(DiscoveryMagic, StringComparison.Ordinal) < 0) continue;
                    string reply = "{\"netpen\":\"mobile\",\"version\":\"1.3.5\",\"name\":\"" + JsonEscape(Environment.MachineName) +
                        "\",\"httpPort\":" + httpPort + ",\"relayPort\":" + relayPort + ",\"publicHost\":\"" + JsonEscape(publicHost) + "\"}";
                    byte[] rb = Encoding.UTF8.GetBytes(reply);
                    udp.Send(rb, rb.Length, ep);
                }
                catch (Exception ex) { Log("发现服务异常: " + ex.Message); Thread.Sleep(300); }
            }
        }
    }
}