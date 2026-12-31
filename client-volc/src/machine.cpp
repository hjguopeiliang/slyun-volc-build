#include "machine.h"

#include <windows.h>
#include <bcrypt.h>
#include <iphlpapi.h>
#include <psapi.h>
#include <sstream>
#include <cstdio>
#include <malloc.h>

#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "iphlpapi.lib")

namespace machine {

static std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return "";
    int len = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(len, 0);
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], len, nullptr, nullptr);
    return s;
}

static std::string ToHex(const BYTE* data, size_t n) {
    std::string out;
    out.reserve(n * 2);
    char hex[3];
    for (size_t i = 0; i < n; ++i) {
        snprintf(hex, sizeof(hex), "%02x", data[i]);
        out += hex;
    }
    return out;
}

static std::string Sha256Hex(const std::string& input) {
    BCRYPT_ALG_HANDLE hAlg = nullptr;
    BCRYPT_HASH_HANDLE hHash = nullptr;
    BYTE hash[32] = {0};
    ULONG hashLen = 32;

    if (BCryptOpenAlgorithmProvider(&hAlg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) {
        return "";
    }
    if (BCryptCreateHash(hAlg, &hHash, nullptr, 0, nullptr, 0, 0) == 0) {
        BCryptHashData(hHash, (PUCHAR)input.data(), (ULONG)input.size(), 0);
        BCryptFinishHash(hHash, hash, hashLen, 0);
        BCryptDestroyHash(hHash);
    }
    BCryptCloseAlgorithmProvider(hAlg, 0);
    return ToHex(hash, 32);
}

std::wstring ComputerName() {
    wchar_t buf[256] = {0};
    DWORD len = 256;
    if (!GetComputerNameW(buf, &len)) {
        return L"unknown";
    }
    return buf;
}

static std::string VolumeSerial() {
    wchar_t sysDir[MAX_PATH] = {0};
    GetSystemDirectoryW(sysDir, MAX_PATH);
    wchar_t root[8] = {sysDir[0], L':', L'\\', 0};
    DWORD serial = 0;
    if (!GetVolumeInformationW(root, nullptr, 0, &serial, nullptr, nullptr, nullptr, 0)) {
        serial = 0;
    }
    char buf[16] = {0};
    snprintf(buf, sizeof(buf), "%08lX", serial);
    return buf;
}

static std::string FirstMac() {
    ULONG size = 0;
    GetAdaptersInfo(nullptr, &size);
    if (size == 0) return "";
    PIP_ADAPTER_INFO info = (PIP_ADAPTER_INFO)malloc(size);
    if (!info) return "";
    std::string mac;
    if (GetAdaptersInfo(info, &size) == ERROR_SUCCESS) {
        for (PIP_ADAPTER_INFO p = info; p != nullptr; p = p->Next) {
            if ((p->Type == MIB_IF_TYPE_ETHERNET || p->Type == IF_TYPE_IEEE80211) &&
                p->AddressLength == 6) {
                char m[18] = {0};
                snprintf(m, sizeof(m), "%02X%02X%02X%02X%02X%02X",
                          p->Address[0], p->Address[1], p->Address[2],
                          p->Address[3], p->Address[4], p->Address[5]);
                mac = m;
                break;
            }
        }
    }
    free(info);
    return mac;
}

std::string MachineCode() {
    std::ostringstream oss;
    oss << WideToUtf8(ComputerName()) << "|" << VolumeSerial() << "|" << FirstMac();
    return Sha256Hex(oss.str());
}

std::string OsDescription() {
    HKEY hKey = nullptr;
    std::string product = "Windows";
    std::string build = "";
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE,
                      L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion",
                      0, KEY_READ | KEY_WOW64_64KEY, &hKey) == ERROR_SUCCESS) {
        wchar_t buf[256]; DWORD len = sizeof(buf); DWORD type = 0;
        if (RegQueryValueExW(hKey, L"ProductName", nullptr, &type, (LPBYTE)buf, &len) == ERROR_SUCCESS) {
            product = WideToUtf8(buf);
        }
        len = sizeof(buf);
        if (RegQueryValueExW(hKey, L"CurrentBuildNumber", nullptr, &type, (LPBYTE)buf, &len) == ERROR_SUCCESS) {
            build = WideToUtf8(buf);
        }
        RegCloseKey(hKey);
    }
    return build.empty() ? product : product + " (Build " + build + ")";
}

std::string Arch() {
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    switch (si.wProcessorArchitecture) {
        case PROCESSOR_ARCHITECTURE_AMD64: return "x64";
        case PROCESSOR_ARCHITECTURE_ARM64: return "arm64";
        case PROCESSOR_ARCHITECTURE_INTEL: return "x86";
        default: return "unknown";
    }
}

}  // namespace machine
