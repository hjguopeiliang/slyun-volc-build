#pragma once
#include <windows.h>
#include <string>

/** 基于 WinINet 的极简 HTTP 客户端 */
namespace http {

struct Result {
    bool ok = false;
    DWORD status = 0;
    std::string body;
    std::string error;
};

Result Get(const std::wstring& url);

Result PostJson(const std::wstring& url, const std::string& jsonBody);

}  // namespace http
