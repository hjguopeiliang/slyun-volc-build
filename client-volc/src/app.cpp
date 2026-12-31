#include "app.h"
#include "app_config.h"
#include "logger.h"
#include "machine.h"
#include "http_client.h"
#include "autostart.h"
#include "volc_bridge.h"
#include "webserver.h"
#include "screenshot.h"

#include <windows.h>
#include <shlobj.h>
#include <cstdio>
#include <fstream>
#include <ctime>
#include <psapi.h>
#include <bcrypt.h>
#include <algorithm>
#include <memory>
#include <mutex>
#include <deque>
#include <thread>
#include <nlohmann/json.hpp>

using json = nlohmann::json;

#pragma comment(lib, "psapi.lib")
#pragma comment(lib, "bcrypt.lib")

namespace {

const char* APP_VERSION = "1.0.0";
// 服务端地址（站点下 server 目录）
const char* DEFAULT_SERVER = "https://yk.slyun.ltd/server";

appcfg::Paths g_paths;
appcfg::State g_state;
std::unique_ptr<volc::Bridge> g_bridge;
HANDLE g_stopEvent = nullptr;
std::mutex g_stateMtx;
app::RuntimeStatus g_status;
std::string g_lastHbMsg;
long long g_lastHbTime = 0;
std::thread g_worker;

// GUI 动作异步队列：界面线程只入队，实际 HTTP/业务由工作线程执行，避免界面卡死
enum ActionType { ACT_REGISTER = 1, ACT_HEARTBEAT, ACT_DEP, ACT_SERVER, ACT_AUTOSTART };
std::deque<ActionType> g_actionQ;
std::mutex g_actionQmtx;
std::string g_pendingServerUrl;
bool g_pendingAutostart = false;
bool g_pendingAutostartSet = false;

void EnqueueAction(ActionType a) {
    std::lock_guard<std::mutex> lk(g_actionQmtx);
    g_actionQ.push_back(a);
}

std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return "";
    int len = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(len, 0);
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], len, nullptr, nullptr);
    return s;
}

void MakeDir(const std::wstring& p) {
    CreateDirectoryW(p.c_str(), nullptr);
}

bool DirExists(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

bool FileExists(const std::wstring& p) {
    DWORD a = GetFileAttributesW(p.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

// 火山运行时强制 DLL（主库 + 两个静态强制依赖），缺任一即视为依赖未就绪
bool RuntimeDllsReady(const std::wstring& dir) {
    static const wchar_t* kDlls[] = {
        L"VolcEngineRTC.dll",
        L"openh264-4.dll",
        L"RTCFFmpeg.dll"
    };
    for (const wchar_t* n : kDlls) {
        if (!FileExists(dir + L"\\" + n)) return false;
    }
    return true;
}

bool WriteBinaryFile(const std::wstring& path, const std::string& data) {
    std::ofstream f(path.c_str(), std::ios::binary);
    if (!f) return false;
    f.write(data.data(), data.size());
    return true;
}

std::string HexOf(const BYTE* data, size_t n) {
    std::string out;
    out.reserve(n * 2);
    char hex[3];
    for (size_t i = 0; i < n; ++i) {
        snprintf(hex, sizeof(hex), "%02x", data[i]);
        out += hex;
    }
    return out;
}

std::string Base64Encode(const std::string& in) {
    static const char* kTable =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((in.size() + 2) / 3) * 4);
    size_t i = 0;
    for (; i + 3 <= in.size(); i += 3) {
        unsigned v = ((unsigned char)in[i] << 16) |
                     ((unsigned char)in[i + 1] << 8) |
                     (unsigned char)in[i + 2];
        out += kTable[(v >> 18) & 63];
        out += kTable[(v >> 12) & 63];
        out += kTable[(v >> 6) & 63];
        out += kTable[v & 63];
    }
    size_t rem = in.size() - i;
    if (rem > 0) {
        unsigned v = ((unsigned char)in[i] << 16) |
                     (rem > 1 ? ((unsigned char)in[i + 1] << 8) : 0);
        out += kTable[(v >> 18) & 63];
        out += kTable[(v >> 12) & 63];
        out += rem > 1 ? kTable[(v >> 6) & 63] : '=';
        out += '=';
    }
    return out;
}

std::string Sha256File(const std::wstring& path) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                            OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr);
    if (h == INVALID_HANDLE_VALUE) return "";

    BCRYPT_ALG_HANDLE hAlg = nullptr;
    BCRYPT_HASH_HANDLE hHash = nullptr;
    std::string digest;

    if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0 &&
        BCryptCreateHash(hAlg, &hHash, nullptr, 0, nullptr, 0, 0) == 0) {
        BYTE buf[8192];
        DWORD rd = 0;
        while (ReadFile(h, buf, sizeof(buf), &rd, nullptr) && rd > 0) {
            BCryptHashData(hHash, buf, rd, 0);
        }
        BYTE hash[32];
        ULONG len = 32;
        if (BCryptFinishHash(hHash, hash, len, 0) == 0) {
            digest = HexOf(hash, 32);
        }
        BCryptDestroyHash(hHash);
    }
    BCryptCloseAlgorithmProvider(hAlg, 0);
    CloseHandle(h);
    return digest;
}

bool RunHidden(const std::wstring& cmdLine) {
    STARTUPINFOW si = {sizeof(si)};
    PROCESS_INFORMATION pi = {0};
    si.dwFlags = STARTF_USESHOWWINDOW;
    si.wShowWindow = SW_HIDE;
    BOOL ok = CreateProcessW(nullptr, const_cast<LPWSTR>(cmdLine.c_str()), nullptr, nullptr,
        FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi);
    if (!ok) return false;
    WaitForSingleObject(pi.hProcess, 60000);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return true;
}

bool ExtractZip(const std::wstring& zip, const std::wstring& dir) {
    MakeDir(dir);
    // Win10+ 自带 bsdtar，优先使用；失败再走 PowerShell
    std::wstring tar = L"tar -xf \"" + zip + L"\" -C \"" + dir + L"\"";
    RunHidden(tar);
    if (RuntimeDllsReady(dir)) return true;

    std::wstring ps = L"powershell -NoProfile -Command \"Expand-Archive -Force -LiteralPath '"
                    + zip + L"' -DestinationPath '" + dir + L"'\"";
    RunHidden(ps);
    return RuntimeDllsReady(dir);
}

// ---- CPU 占用采样 ----
ULARGE_INTEGER g_idlePrev = {0}, g_kernelPrev = {0}, g_userPrev = {0};
double CpuPercent() {
    FILETIME idle, kernel, user;
    if (!GetSystemTimes(&idle, &kernel, &user)) return 0.0;
    ULARGE_INTEGER i, k, u;
    i.LowPart = idle.dwLowDateTime;  i.HighPart = idle.dwHighDateTime;
    k.LowPart = kernel.dwLowDateTime; k.HighPart = kernel.dwHighDateTime;
    u.LowPart = user.dwLowDateTime;   u.HighPart = user.dwHighDateTime;

    if (g_idlePrev.QuadPart == 0) {
        g_idlePrev = i; g_kernelPrev = k; g_userPrev = u;
        return 0.0;
    }
    ULONGLONG sys = (k.QuadPart - g_kernelPrev.QuadPart) + (u.QuadPart - g_userPrev.QuadPart);
    ULONGLONG idleDelta = i.QuadPart - g_idlePrev.QuadPart;
    g_idlePrev = i; g_kernelPrev = k; g_userPrev = u;
    if (sys == 0) return 0.0;
    double p = (1.0 - (double)idleDelta / (double)sys) * 100.0;
    return std::max(0.0, std::min(100.0, p));
}

// ---- 业务步骤 ----

bool RegisterIfNeeded(appcfg::State& st) {
    if (!st.device_id.empty()) return true;

    json body;
    body["machine_code"] = st.machine_code;
    body["channel"] = "volc";
    body["hostname"] = WideToUtf8(machine::ComputerName());
    body["os"] = machine::OsDescription();
    body["arch"] = machine::Arch();
    body["app_version"] = APP_VERSION;

    auto r = http::PostJson(appcfg::BuildUrl(st.server_base_url, "api/register.php"), body.dump());
    if (!r.ok) {
        logger::Write(logger::LEVEL_ERROR, "注册请求失败: " + r.error, "reg");
        return false;
    }
    json j;
    try { j = json::parse(r.body); } catch (...) {
        logger::Write(logger::LEVEL_ERROR, "注册响应解析失败", "reg");
        return false;
    }
    if (j.value("code", -1) != 0) {
        logger::Write(logger::LEVEL_ERROR, "注册被拒绝: " + j.value("message", ""), "reg");
        return false;
    }
    st.device_id = j["device"]["device_id"];
    st.token = j["token"];
    st.Save(g_paths.stateFile);
    logger::Write(logger::INFO, "注册成功，设备ID=" + st.device_id, "reg");
    return true;
}

bool EnsureDependency(appcfg::State& st) {
    auto mr = http::Get(appcfg::BuildUrl(st.server_base_url, "api/dep_manifest.php?channel=volc"));
    if (!mr.ok) {
        logger::Write(logger::WARN, "依赖清单获取失败: " + mr.error, "dep");
        return false;
    }
    json m;
    try { m = json::parse(mr.body); } catch (...) { return false; }
    if (m.value("code", -1) != 0) return false;

    const json& dep = m["dep"];
    std::string version = dep.value("version", "");
    st.settings.dep.version = version;
    st.settings.dep.url = dep.value("url", "");
    st.settings.dep.checksum = dep.value("checksum_sha256", "");

    if (version.empty()) return true;  // 服务端未配置运行时包

    // 版本一致且强制 DLL 齐全，视为依赖就绪，不再重复下载
    if (version == st.dep_version_installed && RuntimeDllsReady(g_paths.runtimeDir)) {
        return true;
    }

    logger::Write(logger::INFO, "开始下载依赖包 v" + version, "dep");
    // 优先走渠道网关（服务端记录下载日志），网关失败再回退清单内 CDN 直链
    std::string downloadUrl = "dep_download.php?channel=volc";
    auto dr = http::Get(appcfg::BuildUrl(st.server_base_url, downloadUrl));
    if (!dr.ok && !st.settings.dep.url.empty()) {
        logger::Write(logger::WARN, "网关下载失败，回退 CDN 直链: " + dr.error, "dep");
        dr = http::Get(appcfg::BuildUrl(st.server_base_url, st.settings.dep.url));
    }
    if (!dr.ok) {
        logger::Write(logger::LEVEL_ERROR, "依赖包下载失败: " + dr.error, "dep");
        return false;
    }

    std::wstring tmpZip = g_paths.userDir + L"\\dep_tmp.zip";
    if (!WriteBinaryFile(tmpZip, dr.body)) {
        logger::Write(logger::LEVEL_ERROR, "依赖包写入临时文件失败", "dep");
        return false;
    }

    if (!st.settings.dep.checksum.empty()) {
        std::string actual = Sha256File(tmpZip);
        if (actual != st.settings.dep.checksum) {
            logger::Write(logger::LEVEL_ERROR, "依赖包校验失败，SHA256 不匹配", "dep");
            DeleteFileW(tmpZip.c_str());
            return false;
        }
    }

    if (!ExtractZip(tmpZip, g_paths.runtimeDir)) {
        logger::Write(logger::LEVEL_ERROR, "依赖包解压失败", "dep");
        DeleteFileW(tmpZip.c_str());
        return false;
    }

    DeleteFileW(tmpZip.c_str());
    st.dep_version_installed = version;
    st.Save(g_paths.stateFile);
    logger::Write(logger::INFO, "依赖包 v" + version + " 就绪", "dep");
    return true;
}

bool Heartbeat(appcfg::State& st, volc::Bridge& bridge) {
    MEMORYSTATUSEX ms = {sizeof(ms)};
    GlobalMemoryStatusEx(&ms);

    json stats;
    stats["cpu"] = CpuPercent();
    stats["mem"] = (double)ms.dwMemoryLoad;
    stats["uptime"] = (long long)(GetTickCount64() / 1000);

    const char* captureState = "idle";
    if (bridge.state() == volc::S_ONLINE) captureState = "sharing";
    else if (bridge.state() == volc::S_ERROR) captureState = "error";

    json body;
    body["device_id"] = st.device_id;
    body["token"] = st.token;
    body["status"] = "running";
    body["capture_state"] = captureState;
    body["app_version"] = APP_VERSION;
    body["stats"] = stats;

    auto r = http::PostJson(appcfg::BuildUrl(st.server_base_url, "api/heartbeat.php"), body.dump());

    json j;
    bool parsed = false;
    try { j = json::parse(r.body); parsed = true; } catch (...) {}
    int code = parsed ? j.value("code", -1) : -1;

    // 鉴权失败：本地旧凭证已失效，清空后下一周期重新注册（自愈）
    if (!r.ok || code != 0) {
        if (code == 4011 || r.status == 401 || r.status == 403) {
            g_lastHbMsg = "鉴权失败，已清除凭证待重注册";
            logger::Write(logger::WARN, "设备鉴权失败，清除本地凭证并重新注册", "hb");
            st.device_id.clear();
            st.token.clear();
            st.Save(g_paths.stateFile);
        } else if (!r.ok) {
            g_lastHbMsg = "心跳失败: " + r.error;
            logger::Write(logger::WARN, g_lastHbMsg, "hb");
        } else {
            g_lastHbMsg = "心跳返回: " + j.value("message", "");
            logger::Write(logger::WARN, g_lastHbMsg, "hb");
        }
        return false;
    }

    g_lastHbMsg = "心跳成功";
    g_lastHbTime = (long long)time(nullptr);

    if (j.contains("command")) {
        st.settings.enabled = j["command"].value("enabled", true);
        st.settings.action = j["command"].value("action", "start");
    }
    if (j.contains("config") && j["config"].is_object()) {
        const json& cfg = j["config"];
        st.settings.heartbeat_interval = cfg.value("heartbeat_interval", 30);
        if (cfg.contains("capture") && cfg["capture"].is_object()) {
            const json& c = cfg["capture"];
            st.settings.capture.display_index = c.value("display_index", 0);
            st.settings.capture.width = c.value("width", 1280);
            st.settings.capture.height = c.value("height", 720);
            st.settings.capture.fps = c.value("fps", 15);
            st.settings.capture.bitrate = c.value("video_bitrate", 1200);
            st.settings.capture.enable_audio = c.value("enable_audio", false);
        }
        if (cfg.contains("dep") && cfg["dep"].is_object()) {
            const json& d = cfg["dep"];
            st.settings.dep.version  = d.value("version", st.settings.dep.version);
            st.settings.dep.package  = d.value("package", st.settings.dep.package);
            st.settings.dep.url      = d.value("url", st.settings.dep.url);
            st.settings.dep.checksum = d.value("checksum_sha256", st.settings.dep.checksum);
        }
    }
    if (j.contains("cred") && j["cred"].is_object()) {
        const json& c = j["cred"];
        st.settings.volc.app_id = c.value("app_id", "");
        st.settings.volc.room_id = c.value("room_id", "");
        st.settings.volc.user_id = c.value("user_id", "");
        st.settings.volc.token = c.value("token", "");
    }
    st.Save(g_paths.stateFile);
    return true;
}

void ManageSession(appcfg::State& st, volc::Bridge& bridge) {
    bool wantStart = st.settings.enabled &&
                     st.settings.action == "start" &&
                     st.settings.volc.Valid();

    if (wantStart) {
        if (bridge.state() == volc::S_IDLE || bridge.state() == volc::S_ERROR) {
            if (!bridge.Start(st.settings.volc, st.settings.capture)) {
                logger::Write(logger::LEVEL_ERROR, bridge.lastError(), "volc");
            }
        }
    } else {
        if (bridge.state() != volc::S_IDLE) {
            bridge.Stop();
            logger::Write(logger::INFO, "按服务端指令停止推流", "volc");
        }
    }
}

void UploadLogs(appcfg::State& st) {
    if (logger::PendingCount() == 0) return;

    json body;
    body["device_id"] = st.device_id;
    body["token"] = st.token;
    try {
        body["entries"] = json::parse(logger::DrainPendingJson());
    } catch (...) {
        return;
    }

    auto r = http::PostJson(appcfg::BuildUrl(st.server_base_url, "api/logs.php"), body.dump());
    if (!r.ok) {
        logger::Write(logger::WARN, "日志上报失败: " + r.error, "upload");
    }
}

// 截图指令长轮询：拉取 commands.php，命中 screenshot 指令后截取指定显示器并上传
void PollCommands(appcfg::State& st) {
    if (st.device_id.empty() || st.token.empty()) return;

    json body;
    body["device_id"] = st.device_id;
    body["token"] = st.token;
    body["wait"] = 10;
    auto r = http::PostJson(appcfg::BuildUrl(st.server_base_url, "api/commands.php"), body.dump());

    json j;
    bool parsed = false;
    try { j = json::parse(r.body); parsed = true; } catch (...) {}
    int code = parsed ? j.value("code", -1) : -1;
    if (!r.ok || code != 0) {
        logger::Write(logger::WARN, "指令通道异常: " + (parsed ? j.value("message", "") : r.error), "hb");
        return;
    }
    if (!j.contains("command") || j["command"].is_null()) return;

    const json& cmd = j["command"];
    if (cmd.value("type", "") != "screenshot") return;
    std::string rid = cmd.value("request_id", "");
    logger::Write(logger::INFO, "收到截图指令 request_id=" + rid, "upload");

    auto capShot = shot::Capture(st.settings.capture.display_index);
    if (!capShot.ok) {
        logger::Write(logger::LEVEL_ERROR, "截图失败: " + capShot.error, "upload");
        return;
    }

    json up;
    up["device_id"] = st.device_id;
    up["token"] = st.token;
    up["request_id"] = rid;
    up["mime"] = "image/jpeg";
    up["width"] = capShot.width;
    up["height"] = capShot.height;
    up["captured_at"] = (long long)time(nullptr);
    up["image_base64"] = Base64Encode(capShot.jpeg);

    auto ur = http::PostJson(appcfg::BuildUrl(st.server_base_url, "api/screenshot_upload.php"), up.dump());
    json uj;
    bool uparsed = false;
    try { uj = json::parse(ur.body); uparsed = true; } catch (...) {}
    if (ur.ok && (!uparsed || uj.value("code", -1) == 0)) {
        logger::Write(logger::INFO, "截图上传成功（" + std::to_string(capShot.width) + "×" +
                      std::to_string(capShot.height) + "）", "upload");
    } else {
        logger::Write(logger::WARN, "截图上传失败: " + (uparsed ? uj.value("message", "") : ur.error), "upload");
    }
}

void UpdateStatus() {
    std::lock_guard<std::mutex> lk(g_stateMtx);
    g_status.registered = !g_state.device_id.empty();
    g_status.depReady = !g_state.dep_version_installed.empty();
    g_status.depVersion = g_state.dep_version_installed;
    g_status.autostart = autostart::IsRegistered();
    g_status.trtcState = g_bridge ? g_bridge->state() : volc::S_IDLE;
    g_status.lastError = g_bridge ? g_bridge->lastError() : "";
    g_status.serverUrl = g_state.server_base_url;
    g_status.deviceId = g_state.device_id;
    g_status.machineCode = g_state.machine_code;
    g_status.lastHeartbeat = g_lastHbMsg;
    g_status.lastHeartbeatTime = g_lastHbTime;
}

// 工作线程消费 GUI 入队的动作（HTTP/注册/下载/自启均在此线程执行，且不持状态锁跨 IO）
void DrainActions() {
    std::deque<ActionType> q;
    {
        std::lock_guard<std::mutex> lk(g_actionQmtx);
        q.swap(g_actionQ);
    }
    if (q.empty()) return;

    // 加锁拷贝本地快照，IO 期间不持有 g_stateMtx
    appcfg::State st;
    {
        std::lock_guard<std::mutex> lk(g_stateMtx);
        st = g_state;
    }

    while (!q.empty()) {
        ActionType a = q.front();
        q.pop_front();
        switch (a) {
            case ACT_REGISTER:
                st.device_id.clear();
                st.token.clear();
                RegisterIfNeeded(st);
                break;
            case ACT_HEARTBEAT:
                if (g_bridge) Heartbeat(st, *g_bridge);
                break;
            case ACT_DEP:
                st.dep_version_installed.clear();
                EnsureDependency(st);
                break;
            case ACT_SERVER:
                st.server_base_url = g_pendingServerUrl;
                st.Save(g_paths.stateFile);
                break;
            case ACT_AUTOSTART:
                if (g_pendingAutostartSet) {
                    if (g_pendingAutostart) autostart::Register();
                    else autostart::Unregister();
                }
                break;
        }
    }

    {
        std::lock_guard<std::mutex> lk(g_stateMtx);
        g_state = st;
    }
    UpdateStatus();
}

BOOL WINAPI CtrlHandler(DWORD) {
    if (g_stopEvent) SetEvent(g_stopEvent);
    return TRUE;
}

void WorkerMain() {
    g_paths = appcfg::Paths::Default();
    MakeDir(g_paths.userDir);
    MakeDir(g_paths.runtimeDir);
    MakeDir(g_paths.logDir);
    logger::Init(g_paths.logDir);
    shot::Startup();

    appcfg::State st;
    if (!st.Load(g_paths.stateFile)) {
        st.server_base_url = DEFAULT_SERVER;
        st.Save(g_paths.stateFile);
    }
    if (st.machine_code.empty()) {
        st.machine_code = machine::MachineCode();
        st.Save(g_paths.stateFile);
    }

    {
        std::lock_guard<std::mutex> lk(g_stateMtx);
        g_state = std::move(st);
    }

    autostart::Register();

    g_bridge = std::make_unique<volc::Bridge>();
    g_bridge->SetRuntimeDir(g_paths.runtimeDir);
    g_bridge->setStateCallback([](volc::State s, const std::string& msg) {
        logger::Write(s == volc::S_ONLINE ? logger::INFO : logger::LEVEL_ERROR, "VOLC: " + msg, "volc");
    });

    logger::Write(logger::INFO, "客户端启动 v" + std::string(APP_VERSION), "app");

    while (WaitForSingleObject(g_stopEvent, 1000) == WAIT_TIMEOUT) {
        // 加锁拷贝本地快照，IO/桥接期间不持有 g_stateMtx，避免阻塞界面线程
        appcfg::State st;
        {
            std::lock_guard<std::mutex> lk(g_stateMtx);
            st = g_state;
        }

        bool ok = true;
        try {
            if (st.device_id.empty()) ok = RegisterIfNeeded(st);
            if (ok) ok = EnsureDependency(st);
            if (ok) ok = Heartbeat(st, *g_bridge);
            if (ok) PollCommands(st);

            {
                std::lock_guard<std::mutex> lk(g_stateMtx);
                g_state = st;
            }
            ManageSession(st, *g_bridge);
            UploadLogs(st);
        } catch (const std::exception& e) {
            logger::Write(logger::LEVEL_ERROR, std::string("工作线程异常: ") + e.what(), "app");
            ok = false;
        } catch (...) {
            logger::Write(logger::LEVEL_ERROR, "工作线程未知异常，继续保活", "app");
            ok = false;
        }

        DrainActions();
        UpdateStatus();

        int interval = st.settings.heartbeat_interval > 5 ? st.settings.heartbeat_interval : 30;
        if (!ok) interval = std::min(interval, 10);

        if (WaitForSingleObject(g_stopEvent, interval * 1000) != WAIT_TIMEOUT) break;
    }

    if (g_bridge) g_bridge->Stop();
    shot::Shutdown();
    logger::Write(logger::INFO, "客户端退出", "app");
}

}  // namespace

namespace app {

RuntimeStatus Status() {
    std::lock_guard<std::mutex> lk(g_stateMtx);
    return g_status;
}

const appcfg::Paths& GetPaths() {
    return g_paths;
}

void StartWorker() {
    if (g_worker.joinable()) return;
    g_worker = std::thread(WorkerMain);
}

void StopWorker() {
    if (g_stopEvent) SetEvent(g_stopEvent);
    if (g_worker.joinable()) g_worker.join();
    g_bridge.reset();
}

bool ActionRegister() {
    EnqueueAction(ACT_REGISTER);
    return true;
}

bool ActionHeartbeat() {
    EnqueueAction(ACT_HEARTBEAT);
    return true;
}

bool ActionDownloadDep() {
    EnqueueAction(ACT_DEP);
    return true;
}

bool ActionSetServer(const std::string& url) {
    {
        std::lock_guard<std::mutex> lk(g_stateMtx);
        g_pendingServerUrl = url;
    }
    EnqueueAction(ACT_SERVER);
    return true;
}

bool ActionSetAutostart(bool on) {
    {
        std::lock_guard<std::mutex> lk(g_stateMtx);
        g_pendingAutostart = on;
        g_pendingAutostartSet = true;
    }
    EnqueueAction(ACT_AUTOSTART);
    return true;
}

int Run(bool debug) {
    if (debug) {
        AllocConsole();
        AttachConsole(GetCurrentProcessId());
        freopen("CONOUT$", "w", stdout);
        freopen("CONOUT$", "w", stderr);
    }
    if (!g_stopEvent) g_stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    SetConsoleCtrlHandler(CtrlHandler, TRUE);

    StartWorker();
    webserver::Start();

    if (g_stopEvent) WaitForSingleObject(g_stopEvent, INFINITE);

    webserver::Stop();
    StopWorker();
    return 0;
}

}  // namespace app
