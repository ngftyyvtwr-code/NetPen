/* Used by the popup and the Manifest V3 service worker. */
const NP = (() => {
  // Built-in site rules written once when the extension is installed. Kept as
  // source data rather than a remote preset so fresh installs work offline.
  // Users can reorder or remove them afterwards; updates never overwrite stored rules.
  const BUILTIN_RULES = Object.freeze([
    { pattern: "studio.youtube.com", action: "proxy" },
    { pattern: "instagram.com", action: "proxy" },
    { pattern: "chatgpt.com", action: "proxy" },
    { pattern: "openai.com", action: "proxy" },
    { pattern: "oaistatic.com", action: "proxy" },
    { pattern: "oaiusercontent.com", action: "proxy" },
    { pattern: "chatgpt.livekit.cloud", action: "proxy" },
    { pattern: "host.livekit.cloud", action: "proxy" },
    { pattern: "facebook.com", action: "proxy" },
    { pattern: "fbcdn.net", action: "proxy" },
    { pattern: "fbsbx.com", action: "proxy" },
    { pattern: "facebook.net", action: "proxy" },
    { pattern: "fb.com", action: "proxy" },
    { pattern: "fb.me", action: "proxy" },
    { pattern: "cdninstagram.com", action: "proxy" },
    { pattern: "threads.com", action: "proxy" },
    { pattern: "threads.net", action: "proxy" },
    { pattern: "whatsapp.com", action: "proxy" },
    { pattern: "whatsapp.net", action: "proxy" },
    { pattern: "wa.me", action: "proxy" },
    { pattern: "messenger.com", action: "proxy" },
    { pattern: "meta.com", action: "proxy" },
    { pattern: "meta.ai", action: "proxy" },
    { pattern: "muse.ai", action: "proxy" },
    { pattern: "127.0.0.1", action: "direct" },
    { pattern: "microsoft.com", action: "proxy" },
    { pattern: "microsoftonline.com", action: "proxy" },
    { pattern: "microsoft365.com", action: "proxy" },
    { pattern: "live.com", action: "proxy" },
    { pattern: "live.net", action: "proxy" },
    { pattern: "outlook.com", action: "proxy" },
    { pattern: "office.com", action: "proxy" },
    { pattern: "office365.com", action: "proxy" },
    { pattern: "office.net", action: "proxy" },
    { pattern: "onedrive.com", action: "proxy" },
    { pattern: "sharepoint.com", action: "proxy" },
    { pattern: "msn.com", action: "proxy" },
    { pattern: "bing.com", action: "proxy" },
    { pattern: "bing.net", action: "proxy" },
    { pattern: "xbox.com", action: "proxy" },
    { pattern: "xboxlive.com", action: "proxy" },
    { pattern: "xboxservices.com", action: "proxy" },
    { pattern: "aka.ms", action: "proxy" },
    { pattern: "msftauth.net", action: "proxy" },
    { pattern: "msftauthimages.net", action: "proxy" },
    { pattern: "msidentity.com", action: "proxy" },
    { pattern: "msauth.net", action: "proxy" },
    { pattern: "sfx.ms", action: "proxy" },
    { pattern: "azure.com", action: "proxy" },
    { pattern: "azureedge.net", action: "proxy" },
    { pattern: "azurewebsites.net", action: "proxy" },
    { pattern: "azurefd.net", action: "proxy" },
    { pattern: "windows.com", action: "proxy" },
    { pattern: "windowsupdate.com", action: "proxy" },
    { pattern: "windows.net", action: "proxy" },
    { pattern: "msedge.net", action: "proxy" },
    { pattern: "msocdn.com", action: "proxy" },
    { pattern: "cloud.microsoft", action: "proxy" },
    { pattern: "copilot.com", action: "proxy" },
    { pattern: "skype.com", action: "proxy" },
    { pattern: "visualstudio.com", action: "proxy" }
  ]);
  function builtinRules() {
    return BUILTIN_RULES.map(r => ({ pattern: r.pattern, action: r.action }));
  }
  // Safe fresh-install defaults: never take over the browser proxy or assume a
  // specific accelerator port. The desktop app can sync proxyString through
  // managed storage; manual users fill in their own local SOCKS5 endpoint.
  const defaults = {
    enabled: false, proxyString: "",
    defaultAction: "direct", rules: builtinRules()
  };

  // URL handles IDNA, IPv6, ports and canonicalization consistently with the tab.
  function normalizePattern(input) {
    if (typeof input !== "string") return "";
    const authority = input.trim().replace(/^https?:\/\//i, "").split(/[/?#]/, 1)[0]
      .replace(/^(?:\*\.)+/, "").replace(/^\./, "");
    if (!authority || /[\s@%\\*]/.test(authority) || authority.endsWith(":")) return "";
    try {
      const parsed = new URL("http://" + authority);
      if (parsed.port === "0") return "";
      const h = parsed.hostname.toLowerCase().replace(/\.$/, "");
      if (h.startsWith("[")) return h; // IPv6 has already been checked by URL.
      if (h.length > 253 || !h.split(".").every(s =>
        /^[a-z0-9_](?:[a-z0-9_-]{0,61}[a-z0-9_])?$/.test(s))) return "";
      return h;
    } catch { return ""; }
  }

  // Keep PAC fallback lists. Convert the old README's HTTP alias to PROXY.
  function normalizeProxy(input) {
    if (typeof input !== "string" || /[\r\n]/.test(input)) return "";
    const result = [];
    for (const item of input.trim().split(/\s*;\s*/)) {
      if (/^DIRECT$/i.test(item)) {
        if (!result.length) return "";
        result.push("DIRECT");
        continue;
      }
      const m = /^(PROXY|HTTP|HTTPS|SOCKS|SOCKS4|SOCKS5|QUIC)\s+(\[[^\]]+\]|[^\s:/?#@*]+):(\d{1,5})$/i.exec(item);
      if (!m || +m[3] < 1 || +m[3] > 65535 || m[2].startsWith(".")) return "";
      const host = normalizePattern(m[2]);
      if (!host) return "";
      const scheme = m[1].toUpperCase();
      result.push(({ HTTP: "PROXY", SOCKS4: "SOCKS" }[scheme] || scheme) + " " + host + ":" + Number(m[3]));
    }
    return result.join("; ");
  }

  function rulePattern(rule) {
    return rule && ["proxy", "direct"].includes(rule.action) ? normalizePattern(rule.pattern) : "";
  }

  function resolve(cfg, host) {
    const h = normalizePattern(host);
    for (const rule of cfg.rules) {
      const pattern = rulePattern(rule);
      if (pattern && (h === pattern || h.endsWith("." + pattern))) return { action: rule.action, pattern };
    }
    return { action: cfg.defaultAction === "proxy" ? "proxy" : "direct", pattern: "" };
  }

  function upsert(rules, pattern, action) {
    const result = rules.filter(r => rulePattern(r) !== pattern);
    // Preserve more specific exceptions when adding a parent domain, and
    // insert before broader rules so that the requested rule is reachable.
    const i = result.findIndex(r => {
      const parent = rulePattern(r);
      return parent && pattern.endsWith("." + parent);
    });
    result.splice(i < 0 ? result.length : i, 0, { pattern, action });
    return result;
  }

  function buildPac(cfg) {
    const proxy = normalizeProxy(cfg.proxyString);
    if (!proxy) throw Error("代理地址无效");
    const rules = [];
    for (const rule of cfg.rules) {
      const p = rulePattern(rule);
      if (!p) throw Error("存在无效规则");
      rules.push([p.replace(/^\[|\]$/g, ""), rule.action === "direct" ? "DIRECT" : proxy]);
    }
    return [
      "function FindProxyForURL(url, host) {",
      "  host = String(host || '').toLowerCase().replace(/\\.$/, '').replace(/^\\[|\\]$/g, '');",
      "  var rules = " + JSON.stringify(rules) + ";",
      "  for (var i = 0; i < rules.length; i++) {",
      "    var p = rules[i][0];",
      "    if (host === p || host.slice(-(p.length + 1)) === '.' + p) return rules[i][1];",
      "  }",
      "  return " + JSON.stringify(cfg.defaultAction === "proxy" ? proxy : "DIRECT") + ";",
      "}"
    ].join("\n");
  }

  return { defaults, builtinRules, normalizePattern, normalizeProxy, rulePattern, resolve, upsert, buildPac };
})();
