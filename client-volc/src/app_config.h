#pragma once
#include <string>

/** 客户端本地状态与服务端下发配置（火山引擎 RTC 渠道） */
namespace appcfg {

struct CaptureConfig {
    int display_index = 0;
    int width = 1280;
    int height = 720;
    int fps = 15;
    int bitrate = 1200;
    bool enable_audio = false;
};

struct DepConfig {
    std::string version;
    std::string package;
    std::string checksum;
    std::string url;
};

/** 火山引擎 RTC 凭证（服务端统一 cred 块下发） */
struct VolcCredential {
    std::string app_id;
    std::string room_id;
    std::string user_id;
    std::string token;

    bool Valid() const {
        return !app_id.empty() && !user_id.empty() && !token.empty() && !room_id.empty();
    }
};

struct Settings {
    int heartbeat_interval = 30;
    CaptureConfig capture;
    DepConfig dep;
    VolcCredential volc;
    bool enabled = true;
    std::string action = "start";
};

struct State {
    std::string server_base_url;   // 例如 https://host/server
    std::string device_id;
    std::string token;
    std::string machine_code;
    std::string dep_version_installed;
    Settings settings;

    bool Save(const std::wstring& path) const;
    bool Load(const std::wstring& path);
};

struct Paths {
    std::wstring userDir;       // 客户端 exe 所在目录
    std::wstring runtimeDir;    // 运行时 DLL 目录（与 exe 同目录）
    std::wstring stateFile;
    std::wstring logDir;        // 日志目录（与 exe 同目录）

    static Paths Default();
};

/** 拼接接口地址：支持完整 URL、根路径（/开头）、相对路径 */
std::wstring BuildUrl(const std::string& base, const std::string& path);

}  // namespace appcfg
