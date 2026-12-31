#include "http_client.h"
#include "logger.h"

#include <windows.h>
#include <wininet.h>
#include <chrono>

#pragma comment(lib, "wininet.lib")

namespace {
std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return "";
    int len = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(len, 0);
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], len, nullptr, nullptr);
    return s;
}
}

namespace http {
namespace {

struct Url {
    std::wstring host;
    std::wstring path;
    int port = 0;
    bool https = false;
};

bool ParseUrl(const std::wstring& url, Url& out) {
    size_t pos = 0;
    if (url.substr(0, 7) == L"http://") {
        out.https = false; pos = 7;
    } else if (url.substr(0, 8) == L"https://") {
        out.https = true; pos = 8;
    } else {
        return false;
    }

    size_t slash = url.find(L'/', pos);
    std::wstring hostPort = (slash == std::wstring::npos) ? url.substr(pos) : url.substr(pos, slash - pos);
    out.path = (slash == std::wstring::npos) ? L"/" : url.substr(slash);

    size_t colon = hostPort.find(L':');
    if (colon != std::wstring::npos) {
        out.host = hostPort.substr(0, colon);
        out.port = _wtoi(hostPort.substr(colon + 1).c_str());
    } else {
        out.host = hostPort;
        out.port = out.https ? 443 : 80;
    }
    return !out.host.empty();
}

Result Request(const wchar_t* method, const std::wstring& url, const std::string& body) {
    Result res;
    auto t0 = std::chrono::steady_clock::now();

    Url u;
    if (!ParseUrl(url, u)) {
        res.error = "URL 解析失败";
        logger::WriteReq(logger::LEVEL_ERROR, "请求失败", "?", WideToUtf8(url), 0, 0, 0, res.error);
        return res;
    }

    std::wstring disp = (u.https ? L"https://" : L"http://") + u.host + u.path;
    std::string methodUtf8 = WideToUtf8(std::wstring(method));
    std::string urlUtf8 = WideToUtf8(disp);

    auto finish = [&](const std::string& err) {
        auto t1 = std::chrono::steady_clock::now();
        double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        res.ok = (res.status >= 200 && res.status < 300) && err.empty();
        res.error = err;
        logger::WriteReq(
            err.empty() ? logger::INFO : logger::WARN,
            err.empty() ? "请求完成" : "请求失败",
            methodUtf8, urlUtf8, (int)res.status, (long long)res.body.size(), ms, err);
    };

    HINTERNET hSession = InternetOpenW(L"SlyunMonitor/1.0", INTERNET_OPEN_TYPE_DIRECT, nullptr, nullptr, 0);
    if (!hSession) {
        finish("InternetOpen 失败");
        return res;
    }

    // 网络异常时避免工作线程被无限期阻塞，连接/发送/接收均设 15 秒超时
    DWORD timeoutMs = 15000;
    InternetSetOptionW(hSession, INTERNET_OPTION_CONNECT_TIMEOUT, &timeoutMs, sizeof(timeoutMs));
    InternetSetOptionW(hSession, INTERNET_OPTION_SEND_TIMEOUT, &timeoutMs, sizeof(timeoutMs));
    InternetSetOptionW(hSession, INTERNET_OPTION_RECEIVE_TIMEOUT, &timeoutMs, sizeof(timeoutMs));

    HINTERNET hConnect = InternetConnectW(hSession, u.host.c_str(), (WORD)u.port,
        nullptr, nullptr, INTERNET_SERVICE_HTTP, 0, 0);
    if (!hConnect) {
        finish("InternetConnect 失败: " + std::to_string(GetLastError()));
        InternetCloseHandle(hSession);
        return res;
    }

    DWORD flags = u.https ? INTERNET_FLAG_SECURE : 0;
    HINTERNET hReq = HttpOpenRequestW(hConnect, method, u.path.c_str(), nullptr,
        nullptr, nullptr, flags, 0);
    if (!hReq) {
        finish("HttpOpenRequest 失败: " + std::to_string(GetLastError()));
        InternetCloseHandle(hConnect);
        InternetCloseHandle(hSession);
        return res;
    }

    LPCWSTR headers = L"Content-Type: application/json; charset=utf-8\r\n";
    LPCVOID bodyPtr = body.empty() ? nullptr : (LPCVOID)body.data();
    BOOL sent = HttpSendRequestW(hReq, headers, (DWORD)-1, const_cast<LPVOID>(bodyPtr), (DWORD)body.size());

    if (!sent) {
        finish("HttpSendRequest 失败: " + std::to_string(GetLastError()));
        InternetCloseHandle(hReq);
        InternetCloseHandle(hConnect);
        InternetCloseHandle(hSession);
        return res;
    }

    DWORD status = 0;
    DWORD slen = sizeof(status);
    HttpQueryInfoW(hReq, HTTP_QUERY_STATUS_CODE | HTTP_QUERY_FLAG_NUMBER, &status, &slen, nullptr);
    res.status = status;

    std::string out;
    char buf[4096];
    DWORD read = 0;
    while (InternetReadFile(hReq, buf, sizeof(buf), &read) && read > 0) {
        out.append(buf, read);
    }
    res.body = out;

    finish("");

    InternetCloseHandle(hReq);
    InternetCloseHandle(hConnect);
    InternetCloseHandle(hSession);
    return res;
}

}  // namespace

Result Get(const std::wstring& url) {
    return Request(L"GET", url, "");
}

Result PostJson(const std::wstring& url, const std::string& jsonBody) {
    return Request(L"POST", url, jsonBody);
}

}  // namespace http
