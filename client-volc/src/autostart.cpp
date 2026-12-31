#include "autostart.h"

#include <windows.h>

namespace autostart {
namespace {
    const wchar_t* RUN_KEY    = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
    const wchar_t* VALUE_NAME  = L"SlyunMonitor";
}

std::wstring CurrentExePath() {
    wchar_t buf[MAX_PATH] = {0};
    DWORD n = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    return std::wstring(buf, n);
}

bool IsRegistered() {
    HKEY h;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, KEY_READ, &h) != ERROR_SUCCESS) {
        return false;
    }
    wchar_t buf[MAX_PATH] = {0};
    DWORD len = sizeof(buf);
    DWORD type = 0;
    bool ok = RegQueryValueExW(h, VALUE_NAME, nullptr, &type, (LPBYTE)buf, &len) == ERROR_SUCCESS;
    RegCloseKey(h);
    return ok;
}

bool Register() {
    HKEY h;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, KEY_SET_VALUE, &h) != ERROR_SUCCESS) {
        return false;
    }
    std::wstring exe = CurrentExePath();
    std::wstring quoted = L"\"" + exe + L"\"";
    bool ok = RegSetValueExW(h, VALUE_NAME, 0, REG_SZ,
        (LPBYTE)quoted.c_str(), (DWORD)((quoted.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
    RegCloseKey(h);
    return ok;
}

bool Unregister() {
    HKEY h;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, RUN_KEY, 0, KEY_SET_VALUE, &h) != ERROR_SUCCESS) {
        return false;
    }
    bool ok = RegDeleteValueW(h, VALUE_NAME) == ERROR_SUCCESS;
    RegCloseKey(h);
    return ok;
}

}  // namespace autostart
