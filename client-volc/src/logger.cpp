#include "logger.h"

#include <windows.h>
#include <fstream>
#include <mutex>
#include <deque>
#include <ctime>
#include <sstream>
#include <nlohmann/json.hpp>

using json = nlohmann::json;

namespace logger {
namespace {

    std::mutex g_mtx;
    std::wstring g_dir;
    std::wstring g_logPath;
    std::deque<json> g_pending;
    std::deque<std::string> g_recent;
    std::deque<json> g_recentItems;
    const size_t MAX_PENDING = 500;
    const size_t MAX_RECENT = 300;

    const char* LevelName(Level l) {
        switch (l) {
            case DEBUG: return "DEBUG";
            case INFO:  return "INFO";
            case WARN:  return "WARN";
            case LEVEL_ERROR: return "ERROR";
        }
        return "INFO";
    }

    std::string FormatTime(time_t t, char* buf, size_t n) {
        struct tm tm = *localtime(&t);
        strftime(buf, n, "%Y-%m-%d %H:%M:%S", &tm);
        return buf;
    }

    void RotateIfNeeded() {
        HANDLE h = CreateFileW(g_logPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                nullptr, OPEN_EXISTING, 0, nullptr);
        if (h == INVALID_HANDLE_VALUE) return;
        LARGE_INTEGER sz;
        if (GetFileSizeEx(h, &sz) && sz.QuadPart > 512 * 1024) {
            CloseHandle(h);
            std::wstring old = g_logPath + L".1";
            DeleteFileW(old.c_str());
            MoveFileW(g_logPath.c_str(), old.c_str());
        } else {
            CloseHandle(h);
        }
    }

    // 把结构化条目格式化成展示文本（文件与界面共用同一份格式）
    std::string FormatLine(const json& item) {
        std::ostringstream oss;
        time_t now = (time_t)item.value("ts", (long long)0);
        char timeBuf[32];
        FormatTime(now, timeBuf, sizeof(timeBuf));

        const std::string& level = item.value("level", "INFO");
        const std::string& cat   = item.value("cat", "app");
        const std::string& msg   = item.value("msg", "");

        oss << timeBuf << " [" << level << "] [" << cat << "] " << msg << "\n";

        if (item.contains("req") && item["req"].is_object()) {
            const json& r = item["req"];
            oss << "    └─ " << r.value("method", "") << " " << r.value("url", "")
                << " -> HTTP " << r.value("status", 0)
                << " | " << r.value("ms", 0.0) << " ms"
                << " | " << r.value("bytes", 0LL) << " B";
            if (!r.value("error", "").empty()) {
                oss << " | 错误: " << r.value("error", "");
            }
            oss << "\n";
        }
        return oss.str();
    }

    void WriteLine(const std::string& line) {
        RotateIfNeeded();
        HANDLE h = CreateFileW(g_logPath.c_str(), FILE_APPEND_DATA,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                               OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) return;
        DWORD written = 0;
        SetFilePointer(h, 0, nullptr, FILE_END);
        WriteFile(h, line.data(), (DWORD)line.size(), &written, nullptr);
        CloseHandle(h);
    }

    void Push(const json& item) {
        std::string line = FormatLine(item);
        WriteLine(line);
        g_pending.push_back(item);
        if (g_pending.size() > MAX_PENDING) g_pending.pop_front();
        g_recent.push_back(line);
        if (g_recent.size() > MAX_RECENT) g_recent.pop_front();
        g_recentItems.push_back(item);
        if (g_recentItems.size() > MAX_RECENT) g_recentItems.pop_front();
    }

}  // namespace

void Init(const std::wstring& dir) {
    std::lock_guard<std::mutex> lk(g_mtx);
    g_dir = dir;
    CreateDirectoryW(dir.c_str(), nullptr);
    g_logPath = dir + L"\\client.log";
}

void Write(Level level, const std::string& msg, const char* cat) {
    std::lock_guard<std::mutex> lk(g_mtx);
    time_t now = time(nullptr);
    json item = {
        {"ts", (long long)now},
        {"level", LevelName(level)},
        {"cat", std::string(cat ? cat : "app")},
        {"msg", msg}
    };
    Push(item);
}

void WriteReq(Level level,
              const std::string& msg,
              const std::string& method,
              const std::string& url,
              int status,
              long long bytes,
              double ms,
              const std::string& error) {
    std::lock_guard<std::mutex> lk(g_mtx);
    time_t now = time(nullptr);
    json item = {
        {"ts", (long long)now},
        {"level", LevelName(level)},
        {"cat", "http"},
        {"msg", msg},
        {"req", {
            {"method", method},
            {"url", url},
            {"status", status},
            {"bytes", bytes},
            {"ms", ms},
            {"error", error}
        }}
    };
    Push(item);
}

std::string DrainPendingJson() {
    std::lock_guard<std::mutex> lk(g_mtx);
    json arr = json::array();
    for (auto& item : g_pending) {
        arr.push_back(item);
    }
    g_pending.clear();
    return arr.dump();
}

size_t PendingCount() {
    std::lock_guard<std::mutex> lk(g_mtx);
    return g_pending.size();
}

std::vector<std::string> RecentLines(size_t max) {
    std::lock_guard<std::mutex> lk(g_mtx);
    std::vector<std::string> out;
    if (g_recent.empty()) return out;
    size_t start = g_recent.size() > max ? g_recent.size() - max : 0;
    for (size_t i = start; i < g_recent.size(); ++i) {
        out.push_back(g_recent[i]);
    }
    return out;
}

std::string RecentItemsJson(size_t max) {
    std::lock_guard<std::mutex> lk(g_mtx);
    json arr = json::array();
    if (g_recentItems.empty()) return arr.dump();
    size_t start = g_recentItems.size() > max ? g_recentItems.size() - max : 0;
    for (size_t i = start; i < g_recentItems.size(); ++i) {
        arr.push_back(g_recentItems[i]);
    }
    return arr.dump();
}

void ClearRecent() {
    std::lock_guard<std::mutex> lk(g_mtx);
    g_recent.clear();
    g_recentItems.clear();
}

}  // namespace logger
