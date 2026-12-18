const $ = id => document.getElementById(id);
let state, host = "", revision = 0, managedProxy = "", bridgeProxy = "", bridgeInfo = null;

function routeName(action) { return action === "proxy" ? "代理" : "直连"; }

function renderStatus(status, hint, tone = "", action = "") {
  $("status").textContent = status;
  $("status").className = tone;
  $("route").hidden = !action || !host;
  $("route").className = "badge " + action;
  $("route").textContent = action ? routeName(action) : "";
  $("curHint").textContent = hint;
  $("curHint").title = hint;
}

async function verify() {
  if (!state) return;
  const id = ++revision;
  let snapshot;
  try {
    snapshot = await chrome.proxy.settings.get({ incognito: false });
  } catch {
    if (id === revision) renderStatus("未确认", "暂时无法读取浏览器的代理设置。", "warn");
    return;
  }
  if (id !== revision) return;
  const level = snapshot.levelOfControl;
  const owned = level === "controlled_by_this_extension";
  if (!state.enabled) {
    if (owned) return renderStatus("停用未完成", "浏览器仍在使用 NetPen 配置，请重新开关一次。", "warn");
    return renderStatus("已停用", "本站遵循浏览器设置。可继续编辑规则，启用后应用。");
  }
  if (level === "controlled_by_other_extensions") return renderStatus("有冲突", "其他扩展正在控制浏览器代理。", "warn");
  if (level === "not_controllable") return renderStatus("受限", "当前浏览器策略不允许扩展控制代理。", "warn");
  let desired;
  try { desired = NP.buildPac(state); }
  catch (e) {
    const hint = e.message === "代理地址无效"
      ? "请先填写本机加速器的代理地址，例如 SOCKS5 127.0.0.1:7902，再启用。"
      : e.message + "。请修正后重试。";
    return renderStatus("配置无效", hint, "warn");
  }
  if (!owned || snapshot.value?.mode !== "pac_script" || snapshot.value.pacScript?.data !== desired) {
    return renderStatus("未应用", "浏览器尚未应用当前配置。可关闭后重新启用。", "warn");
  }
  if (!host) return renderStatus("已启用", "打开 HTTP 或 HTTPS 网页后，即可设置本站规则。", "active");
  const { action, pattern } = NP.resolve(state, host);
  const hint = pattern ? "命中规则  " + pattern : "未命中规则，按默认策略处理";
  renderStatus("已启用", hint, "active", action);
}

function iconButton(title, symbol, callback) {
  const button = document.createElement("button");
  button.type = "button";
  button.className = symbol === "remove" ? "del" : "promote";
  button.title = title;
  button.setAttribute("aria-label", title);
  const ns = "http://www.w3.org/2000/svg";
  const svg = document.createElementNS(ns, "svg");
  const use = document.createElementNS(ns, "use");
  use.setAttribute("href", "#" + symbol);
  svg.append(use);
  button.append(svg);
  button.addEventListener("click", callback);
  return button;
}

function renderRules() {
  const box = $("rules");
  const oldScroll = box.scrollTop;
  box.replaceChildren();
  const rules = state.rules;
  $("count").textContent = rules.length;
  if (!rules.length) {
    const empty = document.createElement("div");
    empty.className = "empty";
    empty.textContent = "暂无规则，所有网站使用默认策略";
    box.append(empty);
  }
  rules.forEach((rule, i) => {
    const row = document.createElement("div");
    row.className = "rule";
    const pattern = NP.rulePattern(rule);
    const label = pattern || String(rule?.pattern || "无效规则");
    const pat = document.createElement("span");
    pat.className = "pattern";
    pat.textContent = pat.title = label;
    const badge = document.createElement("span");
    badge.className = "badge " + (pattern ? rule.action : "");
    badge.textContent = pattern ? routeName(rule.action) : "无效";
    const remaining = () => rules.filter((_, j) => j !== i);
    const top = iconButton("置顶 " + label, "top", async () => {
      if (await save({ rules: [rule, ...remaining()] })) box.scrollTop = 0;
    });
    top.disabled = i === 0;
    const del = iconButton("删除 " + label, "remove", () => save({ rules: remaining() }));
    row.append(pat, badge, top, del);
    box.append(row);
  });
  box.scrollTop = oldScroll;
}

function serviceStateLabel(state) {
  switch (state) {
    case "Running": return "服务运行中";
    case "Stopped": return "服务已停止";
    case "NotInstalled": return "服务未安装";
    case "StartPending": return "服务启动中";
    case "StopPending": return "服务停止中";
    case "Paused": return "服务已暂停";
    default: return "";
  }
}

function syncFields() {
  $("enabled").checked = !!state.enabled;
  $("defaultAction").value = state.defaultAction === "proxy" ? "proxy" : "direct";
  const locked = !!(bridgeProxy || managedProxy);
  $("proxyString").disabled = locked;
  const note = $("managedNote");
  note.className = "hint";
  if (bridgeProxy) {
    const st = bridgeInfo && bridgeInfo.connected ? serviceStateLabel(bridgeInfo.serviceState) : "";
    note.hidden = false;
    note.textContent = "已连接 NetPen 本地软件：" + bridgeProxy + (st ? "（" + st + "）" : "");
  } else if (managedProxy) {
    note.hidden = false;
    note.textContent = "已由 NetPen 桌面端自动同步：" + managedProxy;
  } else if (bridgeInfo && bridgeInfo.connected) {
    note.hidden = false;
    note.className = "hint warn";
    note.textContent = "已连接 NetPen 本地软件，但未获取到上游端口；请先在 NetPen 中启动服务或检查上游设置。";
  } else {
    note.hidden = true;
    note.textContent = "";
  }
  $("apply").disabled = locked || $("proxyString").value === state.proxyString;
}

async function readManagedProxy() {
  try {
    if (!chrome.storage.managed) return "";
    const m = await chrome.storage.managed.get(["proxyString"]);
    return NP.normalizeProxy((m && m.proxyString) || "");
  } catch {
    return "";
  }
}

function queryNativeBridge() {
  return new Promise(resolve => {
    try {
      if (!chrome.runtime || typeof chrome.runtime.sendNativeMessage !== "function") return resolve(null);
      chrome.runtime.sendNativeMessage("com.netpen.bridge", { cmd: "getStatus" }, resp => {
        if (chrome.runtime.lastError) return resolve(null);
        resolve(resp && typeof resp === "object" ? resp : null);
      });
    } catch {
      resolve(null);
    }
  });
}

function bridgeProxyFrom(resp) {
  if (!resp || !resp.ok) return "";
  const socks = typeof resp.socks5 === "string" ? resp.socks5.trim() : "";
  return NP.normalizeProxy(socks ? "SOCKS5 " + socks : (typeof resp.proxyString === "string" ? resp.proxyString : ""));
}

async function connectNativeBridge() {
  const resp = await queryNativeBridge();
  if (!resp || !resp.ok) {
    const cached = await chrome.storage.local.get(["bridgeProxy", "bridgeInfo"]);
    bridgeProxy = NP.normalizeProxy((cached && cached.bridgeProxy) || "");
    bridgeInfo = (cached && cached.bridgeInfo) || null;
    return;
  }
  bridgeProxy = bridgeProxyFrom(resp);
  bridgeInfo = {
    connected: true,
    socks5: typeof resp.socks5 === "string" ? resp.socks5 : "",
    listening: !!resp.listening,
    serviceState: typeof resp.serviceState === "string" ? resp.serviceState : "",
    appVersion: typeof resp.appVersion === "string" ? resp.appVersion : "",
    checkedAt: Date.now()
  };
  try { await chrome.storage.local.set({ bridgeProxy, bridgeInfo }); } catch { /* read-only is fine for display */ }
}

async function save(patch) {
  if (!state || $("panel").disabled) return false;
  $("panel").disabled = true;
  $("notice").textContent = "";
  try {
    await chrome.storage.local.set(patch);
    state = { ...state, ...patch };
    if ("rules" in patch) renderRules();
    if ("proxyString" in patch) $("proxyString").value = state.proxyString;
    renderStatus("核对中", "正在核对浏览器设置…");
    // Give the service worker a moment to write. onChange handles normal
    // updates, and this fallback catches rejections with no change event.
    setTimeout(verify, 250);
    return true;
  } catch {
    $("notice").textContent = "保存失败，原配置已保留。请重新尝试。";
    return false;
  } finally {
    syncFields();
    $("panel").disabled = false;
  }
}

function errorFor(input, box, text) {
  $(input).setAttribute("aria-invalid", String(!!text));
  $(box).textContent = text;
}

async function setRule(pattern, action) {
  const rules = NP.upsert(state.rules, pattern, action);
  if (!await save({ rules })) return false;
  const index = rules.findIndex(r => NP.rulePattern(r) === pattern);
  $("rules").children[index]?.scrollIntoView({block: "nearest"});
  return true;
}

async function init() {
  try {
    let loaded = await chrome.storage.local.get({ ...NP.defaults, bridgeProxy: "", bridgeInfo: null });
    if (!Array.isArray(loaded.rules)) throw Error("规则格式异常");
    await connectNativeBridge();
    managedProxy = await readManagedProxy();
    state = { ...loaded };
    if (bridgeProxy) state.proxyString = bridgeProxy;
    else if (managedProxy) state.proxyString = managedProxy;
  } catch {
    renderStatus("读取失败", "无法读取已保存的设置，请重新打开扩展。", "warn");
    return;
  }
  try {
    const [tab] = await chrome.tabs.query({ active: true, currentWindow: true });
    if (/^https?:\/\//i.test(tab?.url)) host = NP.normalizePattern(new URL(tab.url).hostname);
  } catch { /* No active web page. Rules are still editable. */ }
  $("curHost").textContent = host || "当前标签页没有网站";
  $("curHost").title = host;
  $("btnProxy").disabled = $("btnDirect").disabled = !host;
  $("proxyString").value = state.proxyString || "";
  syncFields();
  renderRules();
  $("panel").disabled = false;
  chrome.proxy.settings.onChange.addListener(verify);
  if (chrome.storage.onChanged?.addListener) {
    chrome.storage.onChanged.addListener(async (changes, area) => {
      if (area === "managed" && "proxyString" in changes) {
        const loaded = await chrome.storage.local.get({ ...NP.defaults, bridgeProxy: "", bridgeInfo: null });
        managedProxy = await readManagedProxy();
        state = { ...loaded };
        if (bridgeProxy) state.proxyString = bridgeProxy;
        else if (managedProxy) state.proxyString = managedProxy;
        $("proxyString").value = state.proxyString || "";
        syncFields();
        renderRules();
        verify();
      } else if (area === "local" && ("bridgeProxy" in changes || "bridgeInfo" in changes)) {
        const loaded = await chrome.storage.local.get({ ...NP.defaults, bridgeProxy: "", bridgeInfo: null });
        bridgeProxy = NP.normalizeProxy(loaded.bridgeProxy || "");
        bridgeInfo = loaded.bridgeInfo || null;
        state = { ...loaded };
        if (bridgeProxy) state.proxyString = bridgeProxy;
        else if (managedProxy) state.proxyString = managedProxy;
        $("proxyString").value = state.proxyString || "";
        syncFields();
        verify();
      }
    });
  }
  verify();
}

$("enabled").addEventListener("change", async e => {
  if (e.target.checked && !NP.normalizeProxy(state.proxyString)) {
    e.target.checked = false;
    errorFor("proxyString", "proxyError", "请先填写本机加速器的代理地址再启用，例如 SOCKS5 127.0.0.1:7902。");
    $("proxyString").focus();
    return;
  }
  save({ enabled: e.target.checked });
});
$("defaultAction").addEventListener("change", e => save({ defaultAction: e.target.value }));
$("btnProxy").addEventListener("click", () => setRule(host, "proxy"));
$("btnDirect").addEventListener("click", () => setRule(host, "direct"));
$("newDomain").addEventListener("input", () => errorFor("newDomain", "domainError", ""));
$("addRule").addEventListener("submit", async e => {
  e.preventDefault();
  const p = NP.normalizePattern($("newDomain").value);
  if (!p) return errorFor("newDomain", "domainError", "请输入有效域名或网址，例如 example.org。");
  if (await setRule(p, $("newAction").value)) $("newDomain").value = "";
});
$("proxyString").addEventListener("input", () => {
  errorFor("proxyString", "proxyError", "");
  $("apply").disabled = !!(bridgeProxy || managedProxy) || $("proxyString").value === state.proxyString;
});
$("updateProxy").addEventListener("submit", e => {
  e.preventDefault();
  if (bridgeProxy || managedProxy) return;
  const proxyString = NP.normalizeProxy($("proxyString").value);
  if (!proxyString) return errorFor("proxyString", "proxyError", "示例 SOCKS5 127.0.0.1:7902，端口范围为 1 至 65535。");
  save({ proxyString });
});
init();
