#include "webserver.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include "app.h"
#include "logger.h"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <nlohmann/json.hpp>

using json = nlohmann::json;

#pragma comment(lib, "ws2_32.lib")

namespace {

const uint16_t DEBUG_PORT = 5870;

SOCKET g_listen = INVALID_SOCKET;
std::thread g_thread;
std::atomic<bool> g_stop{false};
std::atomic<bool> g_wsaStarted{false};
std::mutex g_mtx;

std::string StateName(volc::State s) {
    switch (s) {
        case volc::S_ONLINE:      return "online";
        case volc::S_CONNECTING:  return "connecting";
        case volc::S_ERROR:       return "error";
        default:                  return "idle";
    }
}

std::string StatusJson() {
    app::RuntimeStatus st = app::Status();
    json j;
    j["registered"]    = st.registered;
    j["depReady"]      = st.depReady;
    j["depVersion"]    = st.depVersion;
    j["autostart"]     = st.autostart;
    j["trtcState"]     = StateName(st.trtcState);
    j["lastHeartbeat"] = st.lastHeartbeat;
    j["lastHeartbeatTime"] = st.lastHeartbeatTime;
    j["lastError"]     = st.lastError;
    j["serverUrl"]     = st.serverUrl;
    j["deviceId"]      = st.deviceId;
    j["machineCode"]   = st.machineCode;
    return j.dump();
}

std::string LogsJson() {
    return logger::RecentItemsJson(300);
}

void SendAll(SOCKET s, const std::string& data) {
    size_t sent = 0;
    while (sent < data.size()) {
        int n = send(s, data.data() + sent, (int)(data.size() - sent), 0);
        if (n <= 0) break;
        sent += (size_t)n;
    }
}

void SendResponse(SOCKET s, int status, const std::string& contentType,
                  const std::string& body) {
    const char* reason = "OK";
    switch (status) {
        case 400: reason = "Bad Request"; break;
        case 404: reason = "Not Found";  break;
        case 500: reason = "Server Error"; break;
        default:  status = 200;
    }
    std::string head = "HTTP/1.1 " + std::to_string(status) + " " + reason + "\r\n"
        "Content-Type: " + contentType + "; charset=utf-8\r\n"
        "Content-Length: " + std::to_string(body.size()) + "\r\n"
        "Cache-Control: no-store\r\n"
        "Connection: close\r\n"
        "Access-Control-Allow-Origin: *\r\n\r\n";
    SendAll(s, head + body);
}

// 解析请求行：METHOD /path?query HTTP/1.1
bool ParseRequestLine(const std::string& req, std::string& method,
                      std::string& path, std::string& body) {
    size_t lineEnd = req.find("\r\n");
    if (lineEnd == std::string::npos) return false;
    std::string line = req.substr(0, lineEnd);

    size_t sp1 = line.find(' ');
    size_t sp2 = line.find(' ', sp1 + 1);
    if (sp1 == std::string::npos || sp2 == std::string::npos) return false;
    method = line.substr(0, sp1);
    path   = line.substr(sp1 + 1, sp2 - sp1 - 1);

    size_t headEnd = req.find("\r\n\r\n");
    if (headEnd == std::string::npos) return false;
    body = req.substr(headEnd + 4);
    return true;
}

std::string ActionJson(const std::string& body) {
    json req;
    try { req = json::parse(body.empty() ? "{}" : body); } catch (...) {
        return json{{"code", 1}, {"message", "请求体不是合法 JSON"}}.dump();
    }
    std::string act = req.value("act", "");
    bool ok = true;

    if (act == "register")            ok = app::ActionRegister();
    else if (act == "heartbeat")      ok = app::ActionHeartbeat();
    else if (act == "download")       ok = app::ActionDownloadDep();
    else if (act == "autostart_on")   ok = app::ActionSetAutostart(true);
    else if (act == "autostart_off")  ok = app::ActionSetAutostart(false);
    else if (act == "setserver")      ok = app::ActionSetServer(req.value("serverUrl", ""));
    else if (act == "clearlogs") { logger::ClearRecent(); ok = true; }
    else return json{{"code", 1}, {"message", "未知操作: " + act}}.dump();

    return json{{"code", ok ? 0 : 1}, {"act", act}}.dump();
}

// ---------- 调试页面 ----------

std::string HtmlPage() {
    static const char* page = R"HTML(<!DOCTYPE html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>屏幕分享监控 · 调试面板</title>
<style>
  :root{
    --bg:#0b1220; --card:#131c2e; --line:#1e2a3f; --title:#e8eef7;
    --text:#cbd5e1; --muted:#64748b; --accent:#3b82f6; --ok:#22c55e;
    --warn:#f59e0b; --err:#ef4444;
  }
  *{box-sizing:border-box}
  html,body{height:100%}
  body{margin:0;background:var(--bg);color:var(--text);
    font-family:-apple-system,BlinkMacSystemFont,"Segoe UI","Microsoft YaHei",sans-serif;}
  .top{display:flex;align-items:center;gap:12px;padding:16px 22px}
  .logo{width:38px;height:38px;border-radius:10px;background:linear-gradient(135deg,#3b82f6,#2563eb);
    display:flex;align-items:center;justify-content:center;color:#fff;font-weight:700}
  .titles h1{font-size:16px;margin:0;color:var(--title)}
  .titles .sub{font-size:12px;color:var(--muted);margin-top:2px}
  .svc{margin-left:auto;display:flex;align-items:center;gap:8px;font-size:12px;color:var(--muted)}
  .dot{width:8px;height:8px;border-radius:50%;background:var(--ok)}
  .layout{display:flex;gap:16px;padding:0 22px 16px;align-items:stretch;height:calc(100% - 70px)}
  .left{width:360px;flex:0 0 360px;display:flex;flex-direction:column;gap:14px;overflow-y:auto}
  .right{flex:1 1 auto;display:flex;flex-direction:column;min-width:0;
    background:var(--card);border:1px solid var(--line);border-radius:14px;padding:16px}
  .card{background:var(--card);border:1px solid var(--line);border-radius:14px;padding:16px}
  .card-head{display:flex;align-items:center;gap:10px;margin-bottom:12px}
  .card-head::before{content:"";width:3px;height:14px;background:var(--accent);border-radius:2px}
  .card-head h2{font-size:13px;margin:0;color:var(--title)}
  .badge{margin-left:auto;font-size:12px;padding:3px 10px;border-radius:999px;
    background:rgba(34,197,94,.15);color:var(--ok)}
  .badge.off{background:rgba(100,116,139,.2);color:var(--muted)}
  .field{display:flex;justify-content:space-between;gap:12px;font-size:13px;margin:6px 0}
  .field .k{color:var(--muted)}
  .field .v{color:var(--text);word-break:break-all;text-align:right}
  .sub{font-size:12px;color:var(--muted);margin-top:8px;word-break:break-all}
  .err{font-size:12px;color:var(--err);margin-top:6px;word-break:break-all;min-height:0}
  .row{display:flex;align-items:center;gap:10px;flex-wrap:wrap}
  button{font:inherit;font-size:13px;padding:8px 14px;border-radius:9px;border:1px solid var(--line);
    background:#1b2538;color:var(--title);cursor:pointer;transition:background .15s}
  button:hover{background:#243149}
  button.primary{background:var(--accent);border-color:var(--accent);color:#fff}
  button.primary:hover{background:#1d6fe0}
  input{font:inherit;font-size:13px;padding:8px 12px;border:1px solid var(--line);border-radius:9px;
    background:#0f172a;color:var(--title);min-width:0;flex:1}
  input:focus{outline:none;border-color:var(--accent)}
  .right-head{display:flex;align-items:flex-start;gap:10px;margin-bottom:12px}
  .right-head h2{font-size:13px;margin:0;color:var(--title)}
  .right-head .desc{font-size:12px;color:var(--muted);margin-top:3px}
  #clearBtn{margin-left:auto}
  .logbox{flex:1;min-height:0;background:#0a0f1c;border:1px solid var(--line);border-radius:12px;
    padding:14px;overflow-y:auto;font-family:ui-monospace,SFMono-Consolas,Consolas,monospace}
  .log{margin:0 0 10px;font-size:12px;line-height:1.6}
  .ts{color:var(--muted);margin-right:8px}
  .chip{display:inline-block;font-size:11px;padding:1px 8px;border-radius:6px;margin-right:6px}
  .chip.info{background:rgba(34,197,94,.15);color:var(--ok)}
  .chip.warn{background:rgba(245,158,11,.15);color:var(--warn)}
  .chip.err{background:rgba(239,68,68,.15);color:var(--err)}
  .chip.cat{background:rgba(59,130,246,.15);color:var(--accent)}
  .msg{color:var(--text)}
  .req{margin:4px 0 0 18px;font-size:11px;color:var(--muted)}
  .logfoot{display:flex;justify-content:space-between;font-size:12px;color:var(--muted);margin-top:10px}
  @media(max-width:860px){
    .layout{flex-direction:column;height:auto}
    .left{width:100%;flex:none}
    .right{min-height:320px}
  }
</style>
</head>
<body>
  <div class="top">
    <div class="logo">S</div>
    <div class="titles">
      <h1>屏幕分享监控 · 调试面板</h1>
      <div class="sub">本地调试服务 http://127.0.0.1:5870</div>
    </div>
    <div class="svc"><span class="dot"></span>服务运行中</div>
  </div>
  <div class="layout">
    <div class="left">
      <div class="card">
        <div class="card-head"><h2>开机自启</h2><span id="autoBadge" class="badge">已开启</span></div>
        <div class="field"><span class="k">当前状态</span><span class="v" id="auto">—</span></div>
        <div class="field"><span class="k">注册表项</span><span class="v">HKCU\...\Run\SlyunMonitor</span></div>
        <div class="row" style="margin-top:12px">
          <button id="autoOn" class="primary">开启自启</button>
          <button id="autoOff">取消自启</button>
        </div>
      </div>
      <div class="card">
        <div class="card-head"><h2>设备注册</h2><span id="regBadge" class="badge">已注册</span></div>
        <div class="field"><span class="k">当前状态</span><span class="v" id="reg">—</span></div>
        <div class="field"><span class="k">设备 ID</span><span class="v" id="devId">—</span></div>
        <div class="field"><span class="k">机器码</span><span class="v" id="machId">—</span></div>
        <div class="row" style="margin-top:12px"><button id="regBtn" class="primary">重新注册</button></div>
      </div>
      <div class="card">
        <div class="card-head"><h2>心跳与推流</h2><span id="hbBadge" class="badge">正常</span></div>
        <div class="field"><span class="k">心跳状态</span><span class="v" id="hb">—</span></div>
        <div class="field"><span class="k">最近心跳</span><span class="v" id="hbTime">—</span></div>
        <div class="field"><span class="k">推流状态</span><span class="v" id="trtc">—</span></div>
        <div class="err" id="err"></div>
        <div class="row" style="margin-top:12px"><button id="hbBtn" class="primary">立即心跳</button></div>
      </div>
      <div class="card">
        <div class="card-head"><h2>服务器配置</h2><span id="svBadge" class="badge">已配置</span></div>
        <div class="row">
          <input id="serverUrl" placeholder="https://host/server">
          <button id="svBtn" class="primary">保存地址</button>
        </div>
        <div class="sub">服务端接口根地址，需以 http:// 或 https:// 开头，保存后立即生效。</div>
      </div>
      <div class="card">
        <div class="card-head"><h2>依赖下载</h2><span id="depBadge" class="badge">已下载</span></div>
        <div class="field"><span class="k">当前状态</span><span class="v" id="dep">—</span></div>
        <div class="field"><span class="k">已装版本</span><span class="v" id="depVer">—</span></div>
        <div class="row" style="margin-top:12px"><button id="depBtn" class="primary">重新下载</button></div>
      </div>
    </div>

    <div class="right">
      <div class="right-head">
        <div>
          <h2>操作日志</h2>
          <div class="desc">实时展示客户端运行日志（含后台心跳与左侧手动操作），点击 HTTP 请求日志可查看请求与返回详情</div>
        </div>
        <button id="clearBtn">清空显示</button>
      </div>
      <div class="logbox" id="logs"></div>
      <div class="logfoot"><span id="logcount"></span><span class="live">实时滚动中</span></div>
    </div>
  </div>
<script>
  function esc(s){return String(s==null?'':s).replace(/[&<>"']/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c]))}
  const STATE={idle:'空闲',connecting:'连接中',online:'推流中',error:'异常'};
  const CAT={app:'应用',volc:'推流',hb:'心跳',reg:'注册',dep:'依赖',upload:'上传',http:'HTTP',web:'服务'};
  const LV={INFO:'info',WARN:'warn',ERROR:'err',DEBUG:'debug'};
  function fmtTs(ts){const d=new Date((ts||0)*1000);const p=n=>String(n).padStart(2,'0');
    return `${d.getFullYear()}-${p(d.getMonth()+1)}-${p(d.getDate())} ${p(d.getHours())}:${p(d.getMinutes())}:${p(d.getSeconds())}`}
  function setBadge(id,ok,on,off){const el=document.getElementById(id);el.textContent=ok?on:off;el.className='badge'+(ok?'':' off');}
  function renderItem(it){
    const lv=LV[it.level]||'info';
    const cat=CAT[it.cat]||it.cat||'app';
    let h=`<div class="log"><span class="ts">${fmtTs(it.ts)}</span><span class="chip ${lv}">${esc(it.level)}</span><span class="chip cat">${esc(cat)}</span><span class="msg">${esc(it.msg)}</span></div>`;
    if(it.req){const r=it.req;h+=`<div class="req">${esc(r.method)} ${esc(r.url)} → HTTP ${r.status} · ${r.ms} ms · ${r.bytes} B${r.error?' · 错误：'+esc(r.error):''}</div>`;}
    return h;
  }
  async function refresh(){
    try{
      const [sr,lr]=await Promise.all([fetch('/api/status'),fetch('/api/logs')]);
      const s=await sr.json(), l=await lr.json();
      setBadge('autoBadge',s.autostart,'已开启','未开启');
      document.getElementById('auto').textContent=s.autostart?'已写入开机自启':'未开启';
      setBadge('regBadge',s.registered,'已注册','未注册');
      document.getElementById('reg').textContent=s.registered?'已注册':'未注册';
      document.getElementById('devId').textContent=s.deviceId||'尚未注册';
      document.getElementById('machId').textContent=s.machineCode||'—';
      document.getElementById('hb').textContent=s.lastHeartbeat||'—';
      document.getElementById('hbTime').textContent=s.lastHeartbeatTime?fmtTs(s.lastHeartbeatTime):'—';
      document.getElementById('trtc').textContent=STATE[s.trtcState]||s.trtcState;
      document.getElementById('err').textContent=s.lastError?('错误：'+s.lastError):'';
      setBadge('svBadge',!!s.serverUrl,'已配置','未配置');
      if(!document.getElementById('serverUrl').value) document.getElementById('serverUrl').value=s.serverUrl||'';
      setBadge('depBadge',s.depReady,'已下载','未下载');
      document.getElementById('dep').textContent=s.depReady?'已下载':'未就绪';
      document.getElementById('depVer').textContent=s.depVersion||'—';
      const box=document.getElementById('logs');
      const atBottom=box.scrollTop+box.clientHeight>=box.scrollHeight-20;
      box.innerHTML=l.map(renderItem).join('');
      document.getElementById('logcount').textContent=l.length+' 条日志';
      if(atBottom) box.scrollTop=box.scrollHeight;
    }catch(e){}
  }
  async function act(act,extra){
    const body=Object.assign({act},extra||{});
    await fetch('/api/action',{method:'POST',headers:{'Content-Type':'application/json'},body:JSON.stringify(body)});
    refresh();
  }
  document.getElementById('autoOn').onclick=()=>act('autostart_on');
  document.getElementById('autoOff').onclick=()=>act('autostart_off');
  document.getElementById('regBtn').onclick=()=>act('register');
  document.getElementById('hbBtn').onclick=()=>act('heartbeat');
  document.getElementById('depBtn').onclick=()=>act('download');
  document.getElementById('svBtn').onclick=()=>act('setserver',{serverUrl:document.getElementById('serverUrl').value.trim()});
  document.getElementById('clearBtn').onclick=()=>act('clearlogs');
  refresh();
  setInterval(refresh,1500);
</script>
</body>
</html>
)HTML";
    return std::string(page);
}

void HandleClient(SOCKET s) {
    char buf[32768];
    std::string req;
    // 读取到请求头结束，最多若干次
    for (int i = 0; i < 6 && req.find("\r\n\r\n") == std::string::npos; ++i) {
        int n = recv(s, buf, sizeof(buf), 0);
        if (n <= 0) break;
        req.append(buf, n);
    }
    if (req.empty()) { closesocket(s); return; }

    std::string method, path, body;
    if (!ParseRequestLine(req, method, path, body)) {
        SendResponse(s, 400, "application/json", R"({"code":1,"message":"bad request"})");
        closesocket(s); return;
    }

    // 去掉查询串
    size_t q = path.find('?');
    if (q != std::string::npos) path = path.substr(0, q);

    if (method == "GET" && path == "/") {
        SendResponse(s, 200, "text/html", HtmlPage());
    } else if (method == "GET" && path == "/api/status") {
        SendResponse(s, 200, "application/json", StatusJson());
    } else if (method == "GET" && path == "/api/logs") {
        SendResponse(s, 200, "application/json", LogsJson());
    } else if (method == "POST" && path == "/api/action") {
        SendResponse(s, 200, "application/json", ActionJson(body));
    } else {
        SendResponse(s, 404, "application/json", R"({"code":1,"message":"not found"})");
    }
    closesocket(s);
}

void AcceptLoop() {
    while (!g_stop.load()) {
        SOCKET s = accept(g_listen, nullptr, nullptr);
        if (s == INVALID_SOCKET) break;
        HandleClient(s);
    }
}

}  // namespace

namespace webserver {

void Start() {
    std::lock_guard<std::mutex> lk(g_mtx);
    if (g_thread.joinable()) return;

    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) {
        logger::Write(logger::LEVEL_ERROR, "WSAStartup 失败，调试服务未启动", "web");
        return;
    }
    g_wsaStarted.store(true);

    g_listen = socket(AF_INET, SOCK_STREAM, 0);
    if (g_listen == INVALID_SOCKET) {
        logger::Write(logger::LEVEL_ERROR, "创建监听 socket 失败", "web");
        WSACleanup();
        g_wsaStarted.store(false);
        return;
    }

    BOOL reuse = TRUE;
    setsockopt(g_listen, SOL_SOCKET, SO_REUSEADDR, (const char*)&reuse, sizeof(reuse));

    sockaddr_in addr;
    ZeroMemory(&addr, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(DEBUG_PORT);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    if (bind(g_listen, (sockaddr*)&addr, sizeof(addr)) == SOCKET_ERROR ||
        listen(g_listen, 8) == SOCKET_ERROR) {
        logger::Write(logger::LEVEL_ERROR, "调试服务端口 5870 绑定/监听失败（可能被占用）", "web");
        closesocket(g_listen);
        g_listen = INVALID_SOCKET;
        WSACleanup();
        g_wsaStarted.store(false);
        return;
    }

    g_thread = std::thread(AcceptLoop);
    logger::Write(logger::INFO, "本地调试服务已启动 http://127.0.0.1:5870", "web");
}

void Stop() {
    std::lock_guard<std::mutex> lk(g_mtx);
    g_stop.store(true);
    if (g_listen != INVALID_SOCKET) { closesocket(g_listen); g_listen = INVALID_SOCKET; }
    if (g_thread.joinable()) g_thread.join();
    if (g_wsaStarted.exchange(false)) WSACleanup();
}

}  // namespace webserver
