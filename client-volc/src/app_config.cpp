#include "app_config.h"

#include <windows.h>
#include <shlobj.h>
#include <fstream>
#include <nlohmann/json.hpp>

using json = nlohmann::json;

namespace appcfg {
namespace {

std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return L"";
    int len = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(len, 0);
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], len);
    return w;
}

std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return "";
    int len = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(len, 0);
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], len, nullptr, nullptr);
    return s;
}

json CaptureToJson(const CaptureConfig& c) {
    return {
        {"display_index", c.display_index},
        {"width", c.width},
        {"height", c.height},
        {"fps", c.fps},
        {"video_bitrate", c.bitrate},
        {"enable_audio", c.enable_audio}
    };
}

CaptureConfig CaptureFromJson(const json& j) {
    CaptureConfig c;
    if (!j.is_object()) return c;
    c.display_index = j.value("display_index", c.display_index);
    c.width = j.value("width", c.width);
    c.height = j.value("height", c.height);
    c.fps = j.value("fps", c.fps);
    c.bitrate = j.value("video_bitrate", c.bitrate);
    c.enable_audio = j.value("enable_audio", c.enable_audio);
    return c;
}

}  // namespace

Paths Paths::Default() {
    Paths p;

    // 所有文件（运行时 DLL、状态、日志）都放在客户端 exe 所在目录，不再散落到用户目录
    wchar_t exePath[MAX_PATH] = {0};
    DWORD n = GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    std::wstring dir;
    if (n > 0 && n < MAX_PATH) {
        std::wstring s(exePath, n);
        size_t slash = s.find_last_of(L"\\/");
        dir = (slash == std::wstring::npos) ? L"." : s.substr(0, slash);
    } else {
        wchar_t profile[MAX_PATH] = {0};
        SHGetFolderPathW(nullptr, CSIDL_PROFILE, nullptr, 0, profile);
        dir = std::wstring(profile) + L"\\SlyunMonitor";
    }

    p.userDir    = dir;
    p.runtimeDir = dir;            // 运行时 DLL 与 exe 同目录
    p.stateFile  = dir + L"\\state.json";
    p.logDir     = dir;           // 日志文件与 exe 同目录
    return p;
}

bool State::Save(const std::wstring& path) const {
    json j;
    j["server_base_url"] = server_base_url;
    j["device_id"] = device_id;
    j["token"] = token;
    j["machine_code"] = machine_code;
    j["dep_version_installed"] = dep_version_installed;

    json s;
    s["heartbeat_interval"] = settings.heartbeat_interval;
    s["capture"] = CaptureToJson(settings.capture);
    s["dep"] = {
        {"version", settings.dep.version},
        {"package", settings.dep.package},
        {"checksum_sha256", settings.dep.checksum},
        {"url", settings.dep.url}
    };
    s["volc"] = {
        {"app_id", settings.volc.app_id},
        {"room_id", settings.volc.room_id},
        {"user_id", settings.volc.user_id},
        {"token", settings.volc.token}
    };
    s["enabled"] = settings.enabled;
    s["action"] = settings.action;
    j["settings"] = s;

    CreateDirectoryW(path.substr(0, path.find_last_of(L"\\")).c_str(), nullptr);
    std::ofstream f(path.c_str(), std::ios::binary);
    if (!f) return false;
    f << j.dump(2);
    return true;
}

bool State::Load(const std::wstring& path) {
    std::ifstream f(path.c_str(), std::ios::binary);
    if (!f) return false;
    std::string content((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (content.empty()) return false;

    json j;
    try {
        j = json::parse(content);
    } catch (...) {
        return false;
    }

    server_base_url = j.value("server_base_url", server_base_url);
    device_id = j.value("device_id", device_id);
    token = j.value("token", token);
    machine_code = j.value("machine_code", machine_code);
    dep_version_installed = j.value("dep_version_installed", dep_version_installed);

    if (j.contains("settings") && j["settings"].is_object()) {
        const json& s = j["settings"];
        settings.heartbeat_interval = s.value("heartbeat_interval", settings.heartbeat_interval);
        if (s.contains("capture")) settings.capture = CaptureFromJson(s["capture"]);
        if (s.contains("dep")) {
            const json& d = s["dep"];
            settings.dep.version = d.value("version", settings.dep.version);
            settings.dep.package = d.value("package", settings.dep.package);
            settings.dep.checksum = d.value("checksum_sha256", settings.dep.checksum);
            settings.dep.url = d.value("url", settings.dep.url);
        }
        if (s.contains("volc")) {
            const json& t = s["volc"];
            settings.volc.app_id = t.value("app_id", "");
            settings.volc.room_id = t.value("room_id", "");
            settings.volc.user_id = t.value("user_id", "");
            settings.volc.token = t.value("token", "");
        }
        settings.enabled = s.value("enabled", true);
        settings.action = s.value("action", "start");
    }
    return true;
}

static std::string OriginOf(const std::string& base) {
    if (base.empty()) return "";
    std::string scheme;
    size_t pos = 0;
    if (base.substr(0, 7) == "http://") { scheme = "http://"; pos = 7; }
    else if (base.substr(0, 8) == "https://") { scheme = "https://"; pos = 8; }
    else return base;
    size_t slash = base.find('/', pos);
    std::string hostPort = (slash == std::string::npos) ? base.substr(pos) : base.substr(pos, slash - pos);
    return scheme + hostPort;
}

std::wstring BuildUrl(const std::string& base, const std::string& path) {
    if (path.empty()) return Utf8ToWide(base);
    if (path.substr(0, 7) == "http://" || path.substr(0, 8) == "https://") {
        return Utf8ToWide(path);
    }
    std::string b = base;
    while (!b.empty() && b.back() == '/') b.pop_back();
    if (path.front() == '/') {
        return Utf8ToWide(OriginOf(b) + path);
    }
    return Utf8ToWide(b + "/" + path);
}

}  // namespace appcfg
