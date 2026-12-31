#pragma once
#include <string>
#include <vector>

/** 本地日志：写文件 + 暂存待上报队列（结构化，支持 HTTP 请求明细） */
namespace logger {

enum Level { DEBUG = 0, INFO = 1, WARN = 2, LEVEL_ERROR = 3 };

void Init(const std::wstring& dir);

/** 写一条功能日志；cat 为类别（app/reg/dep/hb/trtc/upload/http） */
void Write(Level level, const std::string& msg, const char* cat = "app");

/** 写一条 HTTP 请求日志（同时进入文件与待上报队列） */
void WriteReq(Level level,
              const std::string& msg,
              const std::string& method,
              const std::string& url,
              int status,
              long long bytes,
              double ms,
              const std::string& error);

/** 取出待上报日志，返回 JSON 数组字符串（已清空队列） */
std::string DrainPendingJson();

size_t PendingCount();

/** 最近已格式化日志行的内存快照（线程安全，供调试界面展示，不读磁盘） */
std::vector<std::string> RecentLines(size_t max);

/** 最近结构化日志条目的 JSON 数组（ts/level/cat/msg/req），供调试页彩色标签渲染 */
std::string RecentItemsJson(size_t max);

/** 清空内存中的近期日志（调试页“清空显示”），不影响磁盘日志与待上报队列 */
void ClearRecent();

}  // namespace logger
