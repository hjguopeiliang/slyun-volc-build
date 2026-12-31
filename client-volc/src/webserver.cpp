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
    j["lastError"]     = st.lastError;
    j["serverUrl"]     = st.serverUrl;
    j["deviceId"]      = st.deviceId;
    return j.dump();
}

std::string LogsJson() {
    std::vector<std::string> lines = logger::RecentLines(300);
    json j = json::array();
    for (const auto& l : lines) j.push_back(l);
    return j.dump();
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
    --bg:#f1f5f9; --card:#ffffff; --line:#e2e8f0; --title:#0f172a;
    --text:#334155; --muted:#64748b; --accent:#2563eb; --ok:#16a34a; --warn:#d97706; --err:#dc2626;
  }
  *{box-sizing:border-box}
  html,body{height:100%}
  body{margin:0;background:var(--bg);color:var(--text);
    font-family:-apple-system,BlinkMacSystemFont,"Segoe UI","Microsoft YaHei",sans-serif;}
  .top{display:flex;align-items:center;gap:12px;padding:14px 22px;background:var(--card);
    border-bottom:1px solid var(--line);}
  .top h1{font-size:16px;margin:0;color:var(--title)}
  .badge{font-size:12px;padding:3px 10px;border-radius:999px;background:#ecfdf5;color:var(--ok)}
  .badge.off{background:#fef2f2;color:var(--err)}
  .hint{margin-left:auto;font-size:12px;color:var(--muted)}
  .layout{display:flex;gap:16px;padding:16px 22px;align-items:stretch;height:calc(100% - 59px);}
  .left{width:360px;flex:0 0 360px;display:flex;flex-direction:column;gap:14px;overflow-y:auto;}
  .right{flex:1 1 auto;display:flex;flex-direction:column;min-width:0;
    background:var(--card);border:1px solid var(--line);border-radius:14px;padding:14px 16px;}
  .card{background:var(--card);border:1px solid var(--line);border-radius:14px;padding:16px}
  .card h2{font-size:13px;margin:0 0 12px;color:var(--title)}
  .row{display:flex;align-items:center;gap:10px;flex-wrap:wrap}
  .status{font-size:13px;color:var(--text)}
  .sub{font-size:12px;color:var(--muted);margin-top:6px;word-break:break-all}
  .err{font-size:12px;color:var(--err);margin-top:6px;word-break:break-all;min-height:0}
  button{font:inherit;font-size:13px;padding:8px 14px;border-radius:9px;border:1px solid var(--line);
    background:#f8fafc;color:var(--title);cursor:pointer;transition:background .15s}
  button:hover{background:#eef2f7}
  button.primary{background:var(--accent);border-color:var(--accent);color:#fff}
  button.primary:hover{background:#1d4ed8}
  input{font:inherit;font-size:13px;padding:8px 12px;border:1px solid var(--line);border-radius:9px;
    background:#fff;color:var(--title);min-width:0;flex:1}
  input:focus{outline:none;border-color:var(--accent)}
  .loghead{display:flex;align-items:center;gap:10px;margin-bottom:10px}
  .loghead h2{font-size:13px;margin:0;color:var(--title)}
  .logcount{font-size:12px;color:var(--muted)}
  .logbox{flex:1;min-height:0;background:#0f172a;color:#e2e8f0;border-radius:12px;padding:14px;
    font-family:ui-monospace,SFMono-Consolas,Consolas,monospace;font-size:12px;line-height:1.7;
    overflow-y:auto;white-space:pre-wrap;word-break:break-all}
  @media(max-width:860px){
    .layout{flex-direction:column;height:auto}
    .left{width:100%;flex:none}
    .right{min-height:320px}
  }
</style>
</head>
<body>
  <div class="top">
    <h1>屏幕分享监控 · 调试面板</h1>
    <span id="badge" class="badge">已连接</span>
    <span class="hint">本机回环调试服务 · 127.0.0.1:5870</span>
  </div>
  <div class="layout">
    <div class="left">
      <div class="card">
        <h2>开机自启</h2>
        <div class="row">
          <span class="status" id="auto">—</span>
          <button id="autoOn" class="primary">开启自启</button>
          <button id="autoOff">取消自启</button>
        </div>
      </div>
      <div class="card">
        <h2>设备注册</h2>
        <div class="row">
          <span class="status" id="reg">—</span>
          <button id="regBtn" class="primary">重新注册</button>
        </div>
        <div class="sub" id="devId"></div>
      </div>
      <div class="card">
        <h2>心跳与推流</h2>
        <div class="row">
          <span class="status" id="hb">—</span>
          <button id="hbBtn" class="primary">立即心跳</button>
        </div>
        <div class="sub" id="trtc">推流状态：—</div>
        <div class="err" id="err"></div>
      </div>
      <div class="card">
        <h2>服务器配置</h2>
        <div class="row">
          <input id="serverUrl" placeholder="https://host/server">
          <button id="svBtn" class="primary">保存地址</button>
        </div>
      </div>
      <div class="card">
        <h2>依赖下载</h2>
        <div class="row">
          <span class="status" id="dep">—</span>
          <button id="depBtn" class="primary">重新下载依赖包</button>
        </div>
      </div>
    </div>

    <div class="right">
      <div class="loghead">
        <h2>运行日志</h2>
        <span class="logcount" id="logcount"></span>
      </div>
      <div class="logbox" id="logs"></div>
    </div>
  </div>
<script>
  function esc(s){return String(s==null?'':s).replace(/[&<>"']/g,c=>({'&':'&amp;','<':'&lt;','>':'&gt;','"':'&quot;',"'":'&#39;'}[c]))}
  const STATE={idle:'空闲',connecting:'连接中',online:'推流中',error:'异常'};
  async function refresh(){
    try{
      const [sr,lr]=await Promise.all([fetch('/api/status'),fetch('/api/logs')]);
      const s=await sr.json(), l=await lr.json();
      document.getElementById('badge').className='badge';
      document.getElementById('auto').textContent=s.autostart?'已开启':'未开启';
      document.getElementById('reg').textContent=s.registered?'已注册':'未注册';
      document.getElementById('devId').textContent=s.deviceId?('设备 ID：'+s.deviceId):'尚未注册';
      document.getElementById('hb').textContent=s.lastHeartbeat||'—';
      document.getElementById('trtc').textContent='推流状态：'+(STATE[s.trtcState]||s.trtcState);
      document.getElementById('err').textContent=s.lastError?('错误：'+s.lastError):'';
      document.getElementById('dep').innerHTML=s.depReady?('已就绪 v'+esc(s.depVersion)):'未就绪';
      if(!document.getElementById('serverUrl').value) document.getElementById('serverUrl').value=s.serverUrl||'';
      document.getElementById('logcount').textContent=l.length+' 条';
      const box=document.getElementById('logs');
      const atBottom=box.scrollTop+box.clientHeight>=box.scrollHeight-20;
      box.textContent=l.join('\n');
      if(atBottom) box.scrollTop=box.scrollHeight;
    }catch(e){
      document.getElementById('badge').className='badge off';
    }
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
