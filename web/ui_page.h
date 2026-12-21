#pragma once
// 内嵌资源，无外部字体、脚本和网络依赖。拆成多个 C++ 字符串以兼容 MSVC。
static const char* kUiHtml = R"HTML(<!doctype html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>NetPen · 进程网络控制台</title>
<link rel="icon" href="data:,">
<style>
:root{--bg:#f3f6fb;--panel:white;--line:#dfe5ef;--txt:#1b2944;--muted:#5b6b84;--accent:#4a52d9;--mint:#008369;--red:#bf384c;--amber:#97601c;--mono:Consolas,"Cascadia Mono","Microsoft YaHei UI",monospace}
*{box-sizing:border-box} [hidden]{display:none!important}
body{margin:0;background:var(--bg);color:var(--txt);font:14px/1.6 "Segoe UI","Microsoft YaHei UI",system-ui,sans-serif;font-variant-numeric:tabular-nums}
button,input,textarea{font:inherit;color:inherit}
button,input{background:white;border:1px solid #d8dfeb;border-radius:8px;padding:0 12px;min-height:35px;font-size:13px}
button{display:inline-flex;justify-content:center;align-items:center;gap:6px;font-weight:500;cursor:pointer;white-space:nowrap;transition:background .15s,border-color .15s}
button:hover:not(:disabled){background:#f6f7ff;border-color:#adb6f4;color:#353dc1}
button.primary{color:white;background:var(--accent);border-color:var(--accent)}
button.primary:hover:not(:disabled){background:#393fc0;border-color:#393fc0;color:white}
button.danger,.bad{color:var(--red)}
button:disabled{opacity:.5;cursor:default}
:focus-visible{outline:3px solid #acb6ff;outline-offset:2px}
svg{width:17px;height:17px;fill:none;stroke:currentColor;stroke-width:1.8;stroke-linecap:round;stroke-linejoin:round;flex-shrink:0}
h1,h2,h3,p{margin:0}
h1{font-size:22px;font-weight:700;letter-spacing:-.6px}
h2{display:flex;align-items:center;gap:9px;font-size:16px;font-weight:650}
h2 svg{width:19px;height:19px;color:var(--accent)}
h3{font-size:14px} small,.note{font-size:12px;color:var(--muted)}
.wrap{max-width:1600px;width:95%;margin:auto}
.row,.head,.brand,.states,.metric{display:flex;gap:10px;align-items:center}
.grow{flex:1}.row{flex-wrap:wrap}
header{border-bottom:1px solid var(--line);background:white}
header .wrap{min-height:72px;gap:12px;padding-block:12px}
.logo{width:38px;height:38px}
.subtitle{padding-left:15px;margin-left:5px;border-left:1px solid var(--line);color:var(--muted);font-size:14px}
.states{gap:20px;font-size:13px;margin-right:8px}
.state{display:flex;align-items:center;gap:8px}
.state:before{content:"";width:7px;height:7px;border-radius:50%;background:currentColor;box-shadow:0 0 0 4px color-mix(in srgb,currentColor 9%,white)}
.good{color:var(--mint)}.warn{color:var(--amber)}.muted{color:var(--muted)}
main.wrap{padding:22px 0 32px;display:grid;grid-template-columns:minmax(350px,36fr) minmax(0,64fr);gap:18px}
.wide{grid-column:1/-1}
section{background:var(--panel);border:1px solid var(--line);border-radius:14px;box-shadow:0 2px 4px #23365d04;min-width:0}
.summary{display:grid;grid-template-columns:repeat(4,1fr);padding:20px 0}
.metric{position:relative;gap:15px;padding-inline:clamp(16px,2.2vw,46px)}
.metric+.metric{border-left:1px solid var(--line)}
.metric small{font-size:13px}
.metric b{font-size:25px;letter-spacing:-.7px;font-weight:650;line-height:1.25;display:block}
.metric svg{width:44px;height:44px;padding:11px;color:var(--accent);background:#eef0ff;border-radius:12px}
.metric:nth-child(2) svg{color:#157d70;background:#e4f8f2}
.metric:nth-child(3) svg{color:#2875bf;background:#e7f3ff}
.metric:nth-child(4) svg{color:#b05c27;background:#fff2e7}
.head{padding:15px 20px;min-height:66px;flex-wrap:wrap}
.count{font-size:12px;color:#4b55c7;background:#eef0ff;border-radius:6px;padding:1px 7px}
.plain{background:transparent;border-color:transparent;padding:0 5px;min-height:30px;color:var(--muted)}
.editor{padding:0 20px 18px;display:flex;flex-direction:column;gap:12px}
.editor .head{padding:0;min-height:54px;padding-top:12px}
.path{white-space:nowrap;overflow:hidden;text-overflow:ellipsis;display:block;margin-top:-9px;font-family:var(--mono)}
.codebox{display:flex;overflow:hidden;flex:auto;min-height:252px;border-radius:9px;border:1px solid var(--line);background:#fafbfe}
.codebox:focus-within{border-color:#747be2;box-shadow:0 0 0 3px #eef0fe}
textarea,#numbers{font:13px/23px var(--mono);padding:12px 12px;border:0;margin:0}
#numbers{overflow:hidden;white-space:pre;text-align:right;color:#61708e;background:#f0f3fa;border-right:1px solid #e6ebf5;user-select:none;padding:0 9px}
#numbers div{padding:12px 0 32px}
.gutter{position:relative;width:43px;flex-shrink:0}
.gutter #numbers{position:absolute;inset:0}
textarea{min-width:0;outline:0;resize:none;flex:1;tab-size:4;background:none;color:#2f3b64;white-space:pre;overflow:auto}
textarea::placeholder{color:#78859f}
#feedback{font-size:12px;min-height:20px;overflow-wrap:anywhere}
.editor .row{gap:8px}
.editor .row button{flex:auto}
#save{flex:2}
.tablebox{overflow:auto;height:356px;min-width:0;border-top:1px solid var(--line)}
.stats{overflow:hidden;display:flex;flex-direction:column}
.tablebox{flex:auto}
table{width:100%;border-spacing:0;font-size:13px}
th,td{height:39px;padding:5px 10px;text-align:right;white-space:nowrap;border-bottom:1px solid #ecf0f7}
th:first-child,td:first-child{text-align:left;padding-left:18px;position:sticky;left:0;background:white;max-width:190px;text-overflow:ellipsis;overflow:hidden}
th:last-child,td:last-child{padding-right:18px}
thead th, thead th:first-child,tfoot td,tfoot td:first-child{position:sticky;z-index:1;background:#f6f8fd}
thead th,thead th:first-child{color:var(--muted);font-size:12px;font-weight:500;top:0}
tfoot td,tfoot td:first-child{bottom:0;font-weight:600}
thead th:first-child,tfoot td:first-child{z-index:2}
tbody tr:hover td{background:#f8faff}
td.positive{color:var(--accent);font-weight:600}
td.blank{height:225px;text-align:center;padding:12px;white-space:normal;position:static;word-break:break-word}
.bullet{display:inline-block;height:7px;width:7px;background:#c1cada;border-radius:50%;margin-right:9px;vertical-align:2px}
.bullet.live{background:#1aab8b}
.search{position:relative;color:var(--muted)}
.search svg{position:absolute;top:10px;left:10px;width:15px;height:15px}
.search input{padding-left:32px;max-width:150px;color:var(--txt)}
.check{display:inline-flex;gap:8px;align-items:center;font-size:12px;cursor:pointer}
.check input{appearance:none;background:#9aa6bc;border:0;width:31px;height:18px;border-radius:10px;min-height:0;padding:3px;margin:0;cursor:pointer}
.check input:checked{background:var(--accent)}
.check input:before{display:block;content:"";background:white;border-radius:50%;width:12px;height:12px;transition:transform .15s}
.check input:checked:before{transform:translateX(13px)}
.log{font:13px/1.75 var(--mono);color:#dbe6fc;background:#192641;max-height:245px;overflow:auto;border-radius:0 0 13px 13px;padding:16px 22px;margin:0;white-space:pre-wrap;overflow-wrap:anywhere}
#log-warn{padding:0 20px 12px;font-size:13px}
dialog{border:1px solid var(--line);border-radius:16px;color:inherit;max-width:min(535px,93vw);padding:22px;margin:auto;box-shadow:0 15px 80px #12204040}
dialog::backdrop{background:#141e3c52}
dialog .head{padding:0 0 15px;min-height:0}
dialog p,dialog form{margin-block:9px 16px;font-size:13px}
dialog code{display:block;font:13px/1.9 var(--mono);color:#414e9c;white-space:pre-wrap;word-break:break-word;padding:10px 13px;border-radius:8px;background:#f0f3fb}
dialog label{display:flex;flex:1;flex-direction:column;gap:4px;min-width:155px}
dialog label input{width:100%}
dialog .row{margin-top:12px}
hr{border:0;border-top:1px solid var(--line);margin:21px 0}
#toast{max-width:min(475px,90vw);padding:12px 18px;margin:12px auto 0;position:fixed;left:50%;top:7px;border:1px solid var(--line);border-radius:10px;box-shadow:0 8px 25px #0e173b20;transform:translateX(-50%);background:white;overflow-wrap:anywhere;font-weight:500}
#service-msg{overflow-wrap:anywhere}
@media(max-width:1150px){.wrap{width:96%}main.wrap{gap:12px}.head{padding:14px}.editor{padding-inline:14px}th,td{padding-inline:7px}}
@media(max-width:960px){main.wrap{grid-template-columns:minmax(0,1fr)}.metric{gap:10px;padding-inline:13px}.metric svg{width:36px;height:36px;padding:8px}.metric b{font-size:21px}.subtitle{display:none}}
@media(max-width:680px){.wrap{width:94%}.states{order:4;flex-basis:100%;padding-left:5px}.summary{grid-template-columns:1fr 1fr;gap:16px 0;padding:16px 0}.metric:nth-child(3){border-left:none}.editor .row button{padding:0 7px}.head{gap:8px}main.wrap{padding:14px 0}.stats .head small{order:5;flex-basis:100%}.search input{width:130px}.log{padding:12px;font-size:12px}.stats .head h2{flex-basis:100%}.tablebox{height:300px}.row{gap:8px}}
@media(max-width:380px){.metric svg{display:none}.editor .row button svg{display:none}.head h2{font-size:15px}.editor .row button{font-size:12px}}
@media(min-width:961px) and (max-height:820px){
  header .wrap{min-height:62px;padding-block:10px}main.wrap{gap:14px;padding-block:14px}
  .summary{padding:13px 0}.metric b{font-size:23px}.head{padding-block:10px;min-height:56px}
  .editor{padding-bottom:14px;gap:9px}.codebox{min-height:225px}.tablebox{height:324px}th,td{height:36px}
  .log{padding-block:12px}
}
@media(max-width:680px){
  .stats .head{display:grid;grid-template-columns:1fr auto}
  .stats .head .grow{display:none}.stats .head small{order:0;text-align:right}
  .search input{width:100%;max-width:100%}.check{justify-content:end}
  .tablebox{background:linear-gradient(90deg,transparent,#dce3ef) right / 12px 100% no-repeat}
  .metric b{font-size:19px}
}
</style>
</head>
)HTML"
R"HTML(<body>
<svg style="display:none" xmlns="http://www.w3.org/2000/svg" aria-hidden="true">
<symbol id="settings" viewBox="0 0 24 24"><path d="M4 6h5m4 0h7M4 12h10m4 0h2M4 18h3m4 0h9"/><circle cx="11" cy="6" r="2"/><circle cx="16" cy="12" r="2"/><circle cx="9" cy="18" r="2"/></symbol>
<symbol id="cycle" viewBox="0 0 24 24"><path d="M20 10a8 8 0 0 0-14-4L3 9m0-5v5h5m-4 5a8 8 0 0 0 14 4l3-3m0 5v-5h-5"/></symbol>
<symbol id="close" viewBox="0 0 24 24"><path d="m6 6 12 12M6 18 18 6"/></symbol>
</svg>
<header>
<div class="wrap row">
  <div class="brand"><svg class="logo" viewBox="0 0 40 40" aria-hidden="true">
    <rect width="40" height="40" rx="11" fill="#4a52d9" stroke="none"/>
    <path d="M11 29V11L29 29V11" stroke="white" stroke-width="3.6"/>
    <circle cx="11" cy="29" r="3.4" fill="#60eece" stroke="none"/><circle cx="29" cy="11" r="3.4" fill="white" stroke="none"/>
  </svg><h1>NetPen</h1><span class="subtitle">进程网络控制台</span></div>
  <span class="grow"></span>
  <div class="states"><span class="state muted" id="svc">正在检查服务</span><span class="state muted" id="pipe">正在连接管道</span></div>
  <button id="manage" disabled><svg><use href="#settings"/></svg>服务管理</button>
</div>
</header>
<main class="wrap">
  <section class="wide summary" aria-label="全部进程统计">
    <div class="metric"><svg viewBox="0 0 24 24"><rect x="3" y="4" width="18" height="13" rx="2"/><path d="M12 17v3m-4 0h8M7 8h6m-6 4h3"/></svg><div><small>进程数</small><b id="m-procs">—</b></div></div>
    <div class="metric"><svg viewBox="0 0 24 24"><path d="M2 12h5l3-9 4 18 3-9h5"/></svg><div><small>活动连接</small><b id="m-active">—</b></div></div>
    <div class="metric"><svg viewBox="0 0 24 24"><path d="M4 14v5a2 2 0 0 0 2 2h12a2 2 0 0 0 2-2v-5M12 15V3m-5 5 5-5 5 5"/></svg><div><small>累计上行</small><b id="m-up">—</b></div></div>
    <div class="metric"><svg viewBox="0 0 24 24"><path d="M4 14v5a2 2 0 0 0 2 2h12a2 2 0 0 0 2-2v-5M12 3v12m-5-5 5 5 5-5"/></svg><div><small>累计下行</small><b id="m-down">—</b></div></div>
  </section>
  <section class="editor">
    <div class="head">
      <h2><svg viewBox="0 0 24 24"><path d="M3 6h2m4 0h12M3 12h2m4 0h12M3 18h2m4 0h12"/></svg>分流规则</h2><span class="count" id="count">—</span><span class="grow"></span>
      <button class="plain" id="syntax">格式说明<svg viewBox="0 0 24 24"><circle cx="12" cy="12" r="9"/><path d="M9.5 9a2.5 2.5 0 1 1 4 2l-1.5 1v1m0 3h.01"/></svg></button>
    </div>
    <small class="path" id="path">正在读取文件…</small>
    <div class="codebox">
      <div class="gutter" aria-hidden="true"><div id="numbers"><div>1</div></div></div>
      <textarea id="rules" aria-label="分流规则" spellcheck="false" autocapitalize="off" wrap="off" disabled placeholder="例如&#10;browser.exe proxy 1080&#10;game.exe block&#10;app.exe direct"></textarea>
    </div>
    <div id="feedback" class="muted" role="status">正在读取规则…</div>
    <div class="row">
      <button id="read" title="从磁盘重新读取规则文件">重新读取</button>
      <button id="reload" disabled title="让服务重新加载磁盘上的规则">重载规则</button>
      <button id="save" disabled class="primary" title="Ctrl + S"><svg viewBox="0 0 24 24"><path d="M4 3h12l5 5v13H3V3zM8 3v6h7V3m-8 18v-8h10v8"/></svg><span>保存并应用</span></button>
    </div>
  </section>
  <section class="stats">
    <div class="head">
      <h2><svg viewBox="0 0 24 24"><path d="M4 4v16h16M9 15V9m5 6V4m5 11v-4"/></svg>进程统计</h2><small id="time">正在读取…</small>
      <span class="grow"></span>
      <label class="search"><svg viewBox="0 0 24 24"><circle cx="10" cy="10" r="7"/><path d="m15 15 6 6"/></svg><input id="filter" type="search" placeholder="搜索进程" aria-label="搜索进程"></label>
      <label class="check"><input id="auto" type="checkbox" checked>自动刷新</label>
    </div>
    <div class="tablebox" tabindex="0" aria-label="进程统计表">
      <table>
        <thead><tr><th>进程名</th><th>TCP 包</th><th>代理</th><th>拦截</th><th>UDP 丢弃</th><th>连接</th><th>活动</th><th>上行</th><th>下行</th></tr></thead>
        <tbody></tbody><tfoot></tfoot>
      </table>
    </div>
  </section>
  <section class="wide">
    <div class="head">
      <h2><svg viewBox="0 0 24 24"><rect x="2" y="4" width="20" height="16" rx="3"/><path d="m6 9 3 3-3 3m6 0h5"/></svg>服务日志</h2><small>最近 200 行</small>
      <span class="grow"></span><button id="log-refresh"><svg><use href="#cycle"/></svg>刷新日志</button>
    </div>
    <div id="log-warn" class="bad" hidden></div><pre class="log" id="log" tabindex="0">正在读取日志…</pre>
  </section>
</main>
<dialog id="guide" aria-labelledby="guide-title">
  <div class="head"><h2 id="guide-title">规则格式</h2><span class="grow"></span><button class="plain" aria-label="关闭" onclick="this.closest('dialog').close()"><svg><use href="#close"/></svg></button></div>
  <p>每行写一个进程名或完整路径，再写对应策略。路径含空格时用英文双引号包起来。以 # 开头的行是注释。</p>
  <code># 代理，端口为本地转发端口
browser.exe proxy 1080
# 直接连接
"C:\Program Files\App\app.exe" direct
# 禁止联网
game.exe block</code>
  <p>同一进程按行顺序匹配，子进程未命中时继承最近的上级规则。没有匹配时直连。使用服务时请保持桌面端运行。</p>
  <p>域名策略仅对走代理的程序生效。显式规则优先于模板，域名未知时使用默认策略。示例中的指令均可选。</p>
  <code>@default allow
@domain browser.exe *.example.org deny
@template codex codex.exe
@ask-timeout 10</code>
  <p>allow 走上游，deny 拒绝，direct 直连。当前桌面端没有交互确认窗口，ask 会在 1–60 秒内超时拒绝。模板可选 codex、claude、cursor。</p>
  <p class="note">“重新读取”会把磁盘上的规则载入编辑框。“重载规则”会让服务重新读取磁盘文件。“保存并应用”会先写入文件，再请求服务重载。</p>
</dialog>
<dialog id="service" aria-labelledby="service-title">
  <div class="head"><h2 id="service-title">服务管理</h2><span class="grow"></span><button aria-label="关闭" class="plain" onclick="this.closest('dialog').close()"><svg><use href="#close"/></svg></button></div>
  <h3>NetPenRelay</h3>
  <p class="note">服务模式需要桌面端 NetPenApp 在线。启动或更新服务需要管理员权限。</p>
  <div class="row"><button id="start">启动服务</button><button id="stop">停止服务</button><button id="netfix" title="临时停止服务并重新获取 DHCP 地址；被网关重定向时打开认证页">修复网络</button><span class="grow"></span><button class="danger" id="uninstall">卸载服务</button></div>
  <p class="note">「修复网络」用于连上 Wi‑Fi 后拿不到 IPv4（169.254.x）、认证页不弹出的情况：会临时停止服务、重新获取 DHCP 地址，并在检测到认证页时自动打开。</p>
  <hr>
  <h3>安装或更新服务</h3>
  <p class="note">提交时将覆盖现有配置，并设为开机启动。已运行的服务需手动重启后才能使用新配置。</p>
  <form id="install" autocomplete="off">
    <label>上游 SOCKS5<input id="socks" required placeholder="例如 127.0.0.1:7890" spellcheck="false"></label>
    <div class="row"><label>用户名<input id="user" placeholder="可留空"></label><label>密码<input id="pass" type="password" placeholder="可留空" autocomplete="new-password"></label></div>
    <p class="note">如填写认证信息，用户名和密码将保存在 Windows 服务启动参数中。</p>
    <div class="row"><button type="submit" class="primary" id="apply">安装 / 更新服务</button></div>
  </form>
  <p id="service-msg" role="status"></p>
</dialog>
<div id="toast" hidden role="status"></div>
<script>
)HTML"
R"HTML('use strict';
const $ = id => document.getElementById(id);
const ruleBox=$('rules');
let offline=false, pipe=false, state='', busy=false, changing=false, snapshot=null, savedNote='', readError='', timer, filePath='', diskContent=null;
function toast(s,cls='good'){
  const n=$('toast');
  n.textContent=s; n.className=cls; n.hidden=false;
  clearTimeout(timer); timer=setTimeout(()=>n.hidden=true,5000);
}
async function api(path,body,revision,wait){
  const ctrl=new AbortController();
  const timeout=setTimeout(()=>ctrl.abort(),wait||(body===undefined?9000:25000));
  try{
    const headers=revision?{'X-NetPen-Revision':revision}:{};
    const r=await fetch('/api/'+path,{cache:'no-store',signal:ctrl.signal,headers,method:body===undefined?'GET':'POST',body});
    const json=await r.json();
    return !r.ok||!json ? {ok:false,error:json?.error||'请求失败 '+r.status} : json;
  }catch(e){
    return {ok:false,error:body===undefined?'无法读取数据，请确认本机控制台仍在运行':'未收到操作结果，请核对当前状态后再试'};
  }finally{clearTimeout(timeout)}
}
function mark(el,msg,cls='muted'){
  $(el).textContent=msg;
  $(el).className=cls;
}
function states(){
  const unavailable=offline||!state||state==='Error'||state==='Unknown';
  $('manage').disabled=unavailable;
  $('reload').disabled=offline||busy||!pipe||dirty();
  $('save').disabled=busy||snapshot===null;
  $('read').disabled=busy;
  $('save').querySelector('span').textContent=offline?'保存到文件':'保存并应用';
  const locked=unavailable||changing||state.endsWith('Pending');
  $('start').disabled=locked||state!=='Stopped';
  $('stop').disabled=locked||!['Running','Paused'].includes(state);
  $('uninstall').disabled=locked||state==='NotInstalled';
  $('netfix').disabled=locked;
  $('apply').disabled=locked;
}
const guard=fn=>{
  let active=false;
  return async()=>{ if(active)return; active=true;try{await fn()}finally{active=false} };
};
const refreshStatus=guard(async()=>{
  const s=await api('status');
  state=s.service||'';
  if(s.ok)offline=state==='Offline';
  pipe=!!s.pipe;
  const label={Running:'服务运行中',Stopped:'服务已停止',NotInstalled:'服务未安装',StartPending:'服务启动中',StopPending:'服务停止中',Paused:'服务已暂停',Offline:'离线模式'};
  mark('svc',label[state]||'服务状态未知','state '+(state==='Running'?'good':'warn'));
  mark('pipe',offline?'仅操作测试文件':!s.ok?'控制台未连接':pipe?'管道已连接':'管道未连接','state '+(offline?'muted':pipe?'good':'warn'));
  if(s.rulesPath)$('path').title=$('path').textContent=s.rulesPath;
  states();
  if(offline&&lastStats===null)renderStats();
});
function validPattern(pattern){
  if(pattern==='*')return true;
  const p=pattern.replace(/\.$/,'');
  return p.length<=253&&/^(?:\*\.)?[a-z0-9_-]{1,63}(?:\.[a-z0-9_-]{1,63})*$/i.test(p);
}
function directiveError(line){
  if(/^@default[ \t]+(?:allow|deny|ask|direct)$/i.test(line))return '';
  const timeout=line.match(/^@ask-timeout[ \t]+([0-9]{1,2})$/i);
  if(timeout&&+timeout[1]>=1&&+timeout[1]<=60)return '';
  const tmpl=line.match(/^@template[ \t]+(?:codex|claude|cursor)[ \t]+(?:"([^"]+)"|([^\s"]+))$/i);
  if(tmpl&&(tmpl[1]||tmpl[2]).trim())return '';
  const dom=line.match(/^@domain[ \t]+(?:"([^"]+)"|([^\s"]+))[ \t]+([^ \t]+)[ \t]+(?:allow|deny|ask|direct)$/i);
  if(dom&&(dom[1]||dom[2]).trim()&&validPattern(dom[3]))return '';
  if(/^@ask-timeout\b/i.test(line))return '@ask-timeout 需要 1–60 秒。';
  if(/^@domain\b/i.test(line))return '@domain 需要进程名、域名和 allow、deny、ask 或 direct。';
  if(/^@template\b/i.test(line))return '@template 需要 codex、claude 或 cursor 及进程名。';
  if(/^@default\b/i.test(line))return '@default 需要 allow、deny、ask 或 direct。';
  return '未知指令。可用 @default、@ask-timeout、@template、@domain。';
}
function check(text){
  let count=0,policies=0,error='';
  text.replace(/^\uFEFF/,'').split('\n').forEach((raw,i)=>{
    const line=raw.replace(/^[ \t]+|[ \t]+$/g,'');
    if(!line||line.startsWith('#'))return;
    if(line.startsWith('@')){
      const reason=directiveError(line);
      if(reason){if(!error)error='第 '+(i+1)+' 行：'+reason}
      else policies++;
      return;
    }
    const m=line.match(/^(?:"([^"]+)"|([^\s"]+))[ \t]+(?:(?:direct|block)|proxy[ \t]+(\d{1,5}))$/i);
    if(!m||!(m[1]||m[2]).trim()||m[3]&&(+m[3]<1||+m[3]>65535)){
      if(!error)error='第 '+(i+1)+' 行格式有误。请使用 direct、block 或 proxy 1–65535。';
    }else count++;
  });
  if(!count&&!error)error='请至少填写一条进程规则';
  return {count,policies,error};
}
function dirty(){return snapshot!==null&&ruleBox.value!==snapshot}
function updateEditor(){
  const lines=ruleBox.value.split('\n').length;
  const gutter=$('numbers').firstElementChild;
  if(+gutter.dataset.lines!==lines){
    gutter.textContent=Array.from({length:lines},(_,i)=>i+1).join('\n');
    gutter.dataset.lines=lines;
  }
  $('numbers').scrollTop=ruleBox.scrollTop;
  const info=check(ruleBox.value);
  $('count').textContent=snapshot===null?'—':info.count+' 条'+(info.policies?' · '+info.policies+' 条策略':'');
  if(readError)mark('feedback',readError,'bad');
  else if(snapshot===null)mark('feedback','正在读取规则…');
  else if(info.error)mark('feedback',info.error,'warn');
  else if(dirty())mark('feedback','有未保存的更改 · 按 Ctrl + S 保存','warn');
  else if(savedNote)mark('feedback',savedNote.text,savedNote.cls);
  else mark('feedback','自身规则优先，未匹配时继承上级规则，均未命中则直连。');
  ruleBox.setAttribute('aria-invalid',snapshot!==null&&!!info.error?'true':'false');
  states();
}
async function loadRules(){
  if(busy||dirty()&&!confirm('重新读取会放弃当前未保存的修改，确定继续？'))return;
  busy=true; ruleBox.disabled=true; states();
  const r=await api('rules');
  if(r.ok){
    diskContent=r.exists===false?null:r.content||'';
    ruleBox.value=diskContent||'';
    snapshot=ruleBox.value;
    readError=savedNote='';
    filePath=r.path||'';
    if(filePath)$('path').title=$('path').textContent=filePath;
  }else{
    readError=r.error||'无法读取规则，请重试。';
    if(snapshot===null) $('path').textContent='规则文件未载入';
  }
  ruleBox.disabled=snapshot===null;busy=false;
  updateEditor();
}
async function saveRules(){
  if(busy||snapshot===null)return;
  const value=ruleBox.value,info=check(value);
  if(info.error){toast(info.error,'bad');ruleBox.focus();return}
  busy=true;states();
  // 桌面端和其他标签页可能同时编辑同一个文件。写入前核对磁盘内容。
  const current=await api('rules');
  if(!current.ok||current.path!==filePath||(current.exists===false?null:current.content||'')!==diskContent){
    readError=current.ok?'磁盘上的规则已变化。请先复制修改，再重新读取文件。':'无法核对磁盘规则，未保存。请重试。';
    toast(readError,'bad');busy=false;updateEditor();return;
  }
  const r=await api('rules',value,current.revision);
  if(r.saved||r.ok){
    snapshot=value;diskContent=value;
    savedNote=!r.ok ? {text:'文件已保存，重载失败。'+(r.error||r.reload||'请检查服务状态'),cls:'warn'}
          :r.applied===false?{text:r.reload,cls:offline?'good':'warn'}
          :{text:'规则已保存并应用',cls:'good'};
    readError='';
    toast(savedNote.text,savedNote.cls);
  }else {readError=r.error||'未能保存规则';toast(readError,'bad')}
  busy=false;updateEditor();
}
ruleBox.oninput=()=>{readError='';updateEditor()};
ruleBox.onscroll=()=>$('numbers').scrollTop=ruleBox.scrollTop;
$('save').onclick=saveRules;$('read').onclick=loadRules;
$('reload').onclick=async()=>{
  if(busy||dirty()||!pipe||offline)return;
  busy=true;states();
  const r=await api('reload','');
  toast(r.ok?'已重载磁盘上的规则':r.error||'未能重载规则',r.ok?'good':'bad');
  if(r.ok){savedNote='';updateEditor()}
  busy=false;states();
};
$('syntax').onclick=()=>$('guide').showModal();
window.addEventListener('beforeunload',e=>{if(dirty()){e.preventDefault();e.returnValue=''}});
window.addEventListener('keydown',e=>{
  if((e.ctrlKey||e.metaKey)&&e.key.toLowerCase()==='s'&&!document.querySelector('dialog[open]')){
    e.preventDefault();saveRules();
  }
});
$('manage').onclick=()=>{$('service-msg').textContent='';$('service').showModal()};
$('service').onclose=()=>{$('pass').value=''};
async function service(action,data=''){
  if(changing||offline)return;
  const asks={uninstall:'将停止并卸载 NetPenRelay 服务，规则文件会保留。确定继续？',stop:'停止服务会中断当前转发，确定继续？',install:'将注册自动启动服务并写入当前配置，确定继续？'};
  if(asks[action]&&!confirm(asks[action]))return;
  changing=true;states();mark('service-msg','正在处理…');
  const r=await api('service/'+action,data,undefined,action==='netfix'?80000:undefined);
  const text=r.message||r.error||(r.ok?'操作已完成':'未能完成操作');
  mark('service-msg',text,r.ok?'good':'bad');
  if(!$('service').open)toast(text,r.ok?'good':'bad');
  if(r.ok&&action==='install'){
    $('pass').value='';
    if(!dirty())await loadRules();
  }
  await refreshStatus();
  changing=false;states();
  setTimeout(refreshStatus,1200);
}
for(const a of ['start','stop','uninstall','netfix'])$(a).onclick=()=>service(a);
$('install').onsubmit=e=>{
  e.preventDefault();
  const socks=$('socks').value.trim(),user=$('user').value.trim(),pass=$('pass').value;
  const m=socks.match(/^([^\s"\/\\]+):(\d{1,5})$/);
  if(!m||+m[2]<1||+m[2]>65535){mark('service-msg','请填写主机和 1–65535 范围内的端口','bad');return}
  if(!user&&pass){mark('service-msg','填写密码时也请填写用户名','bad');return}
  service('install',JSON.stringify({socks,user,pass}));
};
)HTML"
R"HTML(let lastStats=null,reason='正在读取进程统计…';
const keys=['tcpPkts','proxiedPkts','blockedPkts','udpDropped','conns','activeConns','upBytes','downBytes'];
function bytes(n){
  let i=0;
  while(n>=1024&&i<5){n/=1024;i++}
  return n.toFixed(i?1:0)+' '+['B','KB','MB','GB','TB','PB'][i];
}
const sum=list=>Object.fromEntries(keys.map(k=>[k,list.reduce((t,p)=>t+p[k],0)]));
const refreshStats=guard(async()=>{
  const r=await api('stats');
  if(!r||r.ok===false||!Array.isArray(r.processes)){
    lastStats=null;
    reason=r.error||'未能读取进程统计';
    mark('time',offline?'离线模式':'暂无实时数据','note');
  }else{
    lastStats=r.processes.filter(p=>p&&typeof p.exe==='string').map(p=>{
      const item={exe:p.exe};
      for(const k of keys)item[k]=Number.isFinite(+p[k])?+p[k]:0;
      return item;
    });
    lastStats.sort((a,b)=>b.proxiedPkts-a.proxiedPkts||b.blockedPkts-a.blockedPkts||b.tcpPkts-a.tcpPkts||a.exe.localeCompare(b.exe));
    mark('time',new Date().toLocaleTimeString('zh-CN',{hour12:false})+' 更新','note');
  }
  const all=sum(lastStats||[]);
  $('m-procs').textContent=lastStats?lastStats.length:'—';
  $('m-active').textContent=lastStats?all.activeConns:'—';
  $('m-up').textContent=lastStats?bytes(all.upBytes):'—';
  $('m-down').textContent=lastStats?bytes(all.downBytes):'—';
  renderStats();
});
function addRow(target,name,p,total=false){
  const tr=target.insertRow();
  const first=tr.insertCell();
  first.textContent=first.title=name;
  if(!total){
    const dot=document.createElement('i');
    dot.className=p.activeConns?'bullet live':'bullet';first.prepend(dot);
  }
  const styles={proxiedPkts:'positive',blockedPkts:'bad',udpDropped:'warn',activeConns:'good'};
  for(const k of keys){
    const td=tr.insertCell();
    td.textContent=k.endsWith('Bytes')?bytes(p[k]):p[k].toLocaleString('zh-CN');
    if(p[k]&&styles[k])td.className=styles[k];
  }
}
function renderStats(){
  const term=$('filter').value.trim().toLowerCase();
  const list=(lastStats||[]).filter(p=>p.exe.toLowerCase().includes(term));
  const body=document.querySelector('tbody'),foot=document.querySelector('tfoot');
  body.replaceChildren();foot.replaceChildren();
  if(!list.length){
    const td=body.insertRow().insertCell();
    td.colSpan=9;td.className='blank muted';
    td.textContent=offline?'离线模式仅编辑测试目录中的规则':!lastStats?reason:term?'没有匹配的进程':'暂无进程流量';
    if(offline)mark('time','离线模式','note');
    return;
  }
  for(const p of list)addRow(body,p.exe,p);
  addRow(foot,(term?'筛选合计':'合计')+' ('+list.length+')',sum(list),true);
}
$('filter').oninput=renderStats;
const refreshLog=guard(async()=>{
  const r=await api('log?tail=200'),el=$('log'),warning=$('log-warn');
  warning.hidden=!!r.ok;
  if(!r.ok){warning.textContent=(r.error||'读取失败')+'，日志未更新。';if(!el.dataset.loaded)el.textContent='—';return}
  el.dataset.loaded='true';
  const follow=el.scrollHeight-el.scrollTop-el.clientHeight<35;
  const text=r.content||'暂无日志';
  if(text!==el.textContent){el.textContent=text;if(follow)el.scrollTop=el.scrollHeight}
});
$('log-refresh').onclick=refreshLog;
$('auto').onchange=()=>{if($('auto').checked){refreshStats();refreshLog()}};
refreshStatus();loadRules();refreshStats();refreshLog();
setInterval(refreshStatus,3000);
setInterval(()=>{if($('auto').checked)refreshStats()},2000);
setInterval(()=>{if($('auto').checked)refreshLog()},5000);
</script>
</body>
</html>
)HTML";
