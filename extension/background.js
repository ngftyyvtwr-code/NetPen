importScripts("common.js");

const BRIDGE_HOST = "com.netpen.bridge";
// Re-read after the preceding write completes. Rapid edits cannot leave an
// earlier PAC installed after the user has disabled or changed the rules.
let pending = Promise.resolve();
let installed = Promise.resolve();
let ready = Promise.resolve();

// On first install (or if storage was wiped), persist the built-in rule set.
// Updates keep whatever the user already stored, including a deliberately empty list.
async function seedBuiltinRules(details) {
  if (!details || (details.reason !== "install" && details.reason !== "update")) return;
  const cur = await chrome.storage.local.get(["rules"]);
  if (!Array.isArray(cur.rules)) {
    await chrome.storage.local.set({ rules: NP.builtinRules() });
  }
}

// Native messaging bridge to the local NetPen desktop executable. If the
// bridge is not registered/available this resolves to null and every caller
// falls back to managed storage or the user's manual settings.
function queryNative() {
  return new Promise(resolve => {
    try {
      if (!chrome.runtime || typeof chrome.runtime.sendNativeMessage !== "function") return resolve(null);
      chrome.runtime.sendNativeMessage(BRIDGE_HOST, { cmd: "getStatus" }, resp => {
        if (chrome.runtime.lastError) return resolve(null);
        resolve(resp && typeof resp === "object" ? resp : null);
      });
    } catch {
      resolve(null);
    }
  });
}

async function refreshBridge() {
  const resp = await queryNative();
  const ok = !!(resp && resp.ok);
  const socks = ok && typeof resp.socks5 === "string" ? resp.socks5.trim() : "";
  const px = NP.normalizeProxy(socks ? "SOCKS5 " + socks : (ok && typeof resp.proxyString === "string" ? resp.proxyString : ""));
  const raw = await chrome.storage.local.get(["enabled", "rules"]);
  const patch = {
    bridgeProxy: px,
    bridgeInfo: {
      connected: ok,
      socks5: socks,
      proxyString: px,
      listening: !!(ok && resp.listening),
      serviceState: ok && typeof resp.serviceState === "string" ? resp.serviceState : "",
      appVersion: ok && typeof resp.appVersion === "string" ? resp.appVersion : "",
      checkedAt: Date.now()
    }
  };
  // First run with a live local bridge: enable automatically only when the
  // user has never saved an explicit on/off preference. A manual toggle wins.
  if (px && !("enabled" in raw) && Array.isArray(raw.rules)) patch.enabled = true;
  await chrome.storage.local.set(patch);
  return px;
}

// Optional managed policy written by NetPen desktop: proxyString points at the
// local accelerator upstream that NetPen itself is using. Invalid/missing values
// fall back to the user's own stored proxyString.
async function managedProxy() {
  try {
    if (!chrome.storage.managed) return "";
    const m = await chrome.storage.managed.get(["proxyString"]);
    return NP.normalizeProxy((m && m.proxyString) || "");
  } catch {
    return "";
  }
}

async function loadConfig() {
  const cfg = await chrome.storage.local.get({ ...NP.defaults, bridgeProxy: "" });
  // Priority: live local NetPen bridge > desktop managed policy > local value.
  let px = NP.normalizeProxy(cfg.bridgeProxy || "");
  if (!px) px = await managedProxy();
  if (px) cfg.proxyString = px;
  return cfg;
}

function applyProxy() {
  pending = pending.then(() => installed).then(() => ready).then(async () => {
    const cfg = await loadConfig();
    if (!cfg.enabled) {
      await chrome.proxy.settings.clear({ scope: "regular" });
      return;
    }
    let data;
    try {
      data = NP.buildPac(cfg);
    } catch (e) {
      // Never leave an earlier PAC hijacking the browser after config turns invalid.
      await chrome.proxy.settings.clear({ scope: "regular" });
      throw e;
    }
    await chrome.proxy.settings.set({
      value: { mode: "pac_script", pacScript: { data } },
      scope: "regular"
    });
  }).catch(e => console.error("NetPen 无法应用当前配置", e));
  return pending;
}

function refreshAndApply() {
  ready = ready.then(() => installed).then(refreshBridge)
    .catch(e => console.error("NetPen 无法读取本地软件状态", e));
  applyProxy();
}

chrome.runtime.onInstalled.addListener(details => {
  installed = seedBuiltinRules(details).catch(e => console.error("NetPen 无法写入内置规则", e));
  refreshAndApply();
});
chrome.runtime.onStartup.addListener(refreshAndApply);
chrome.storage.onChanged.addListener((changes, area) => {
  if (area === "local" && (Object.keys(NP.defaults).some(k => k in changes) || "bridgeProxy" in changes)) applyProxy();
  else if (area === "managed" && "proxyString" in changes) applyProxy();
});