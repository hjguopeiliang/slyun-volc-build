#include "screenshot.h"

#include <windows.h>
#include <gdiplus.h>

#include <vector>
#include <memory>
#include <string>
#include <cstring>
#include <stdexcept>

#pragma comment(lib, "gdiplus.lib")
#pragma comment(lib, "gdi32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "ole32.lib")

namespace shot {
namespace {

using namespace Gdiplus;

ULONG_PTR g_gdipToken = 0;
bool g_gdipStarted = false;

struct MonitorInfo {
    HMONITOR hmon;
    RECT rc;
    bool primary;
};

std::vector<MonitorInfo> EnumMonitors() {
    std::vector<MonitorInfo> list;
    EnumDisplayMonitors(nullptr, nullptr,
        [](HMONITOR hmon, HDC, LPRECT, LPARAM lp) -> BOOL {
            MONITORINFO mi;
            ZeroMemory(&mi, sizeof(mi));
            mi.cbSize = sizeof(mi);
            if (!GetMonitorInfoW(hmon, &mi)) return TRUE;
            MonitorInfo m;
            m.hmon = hmon;
            m.rc = mi.rcMonitor;
            m.primary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
            reinterpret_cast<std::vector<MonitorInfo>*>(lp)->push_back(m);
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&list));
    return list;
}

// 按 MIME 类型查找编码器 CLSID（GDI+ 不能用 CLSIDFromString 解析 mime 字符串）
bool FindEncoderClsid(const wchar_t* mime, CLSID& clsid) {
    UINT num = 0, size = 0;
    if (GetImageEncoders(&num, &size, nullptr) != Ok || num == 0 || size == 0) return false;
    std::vector<BYTE> buf(size);
    ImageCodecInfo* p = reinterpret_cast<ImageCodecInfo*>(buf.data());
    if (GetImageEncoders(&num, &size, p) != Ok) return false;
    for (UINT i = 0; i < num; ++i) {
        if (wcscmp(p[i].MimeType, mime) == 0) { clsid = p[i].Clsid; return true; }
    }
    return false;
}

// 从 IStream 读取全部字节
bool StreamToBytes(IStream* stream, std::string& out) {
    LARGE_INTEGER zero;
    zero.QuadPart = 0;
    if (FAILED(stream->Seek(zero, STREAM_SEEK_SET, nullptr))) return false;
    out.clear();
    char buf[4096];
    ULONG read = 0;
    while (stream->Read(buf, sizeof(buf), &read) == S_OK && read > 0) {
        out.append(buf, read);
    }
    return !out.empty();
}

}  // namespace

void Startup() {
    if (g_gdipStarted) return;
    Gdiplus::GdiplusStartupInput input;
    if (Gdiplus::GdiplusStartup(&g_gdipToken, &input, nullptr) == Gdiplus::Ok) {
        g_gdipStarted = true;
    }
}

void Shutdown() {
    if (g_gdipStarted) {
        Gdiplus::GdiplusShutdown(g_gdipToken);
        g_gdipStarted = false;
        g_gdipToken = 0;
    }
}

Result Capture(int displayIndex) {
    Result res;
    if (!g_gdipStarted) {
        res.error = "GDI+ 未初始化";
        return res;
    }

    auto monitors = EnumMonitors();
    if (monitors.empty()) {
        res.error = "未枚举到显示器";
        return res;
    }

    // 选择目标显示器：优先按序号；序号越界回退主屏，再回退第一个
    const MonitorInfo* target = nullptr;
    if (displayIndex >= 0 && displayIndex < (int)monitors.size()) {
        target = &monitors[displayIndex];
    }
    if (!target) {
        for (const auto& m : monitors) {
            if (m.primary) { target = &m; break; }
        }
    }
    if (!target) target = &monitors[0];

    const RECT& rc = target->rc;
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    if (w <= 0 || h <= 0) {
        res.error = "显示器尺寸无效";
        return res;
    }

    HDC hdc = GetDC(nullptr);  // 整个虚拟屏幕 DC，BitBlt 按显示器绝对坐标取源
    if (!hdc) {
        res.error = "获取屏幕 DC 失败";
        return res;
    }

    HDC mem = CreateCompatibleDC(hdc);
    HBITMAP bmp = CreateCompatibleBitmap(hdc, w, h);
    HBITMAP oldBmp = (HBITMAP)SelectObject(mem, bmp);
    BitBlt(mem, 0, 0, w, h, hdc, rc.left, rc.top, SRCCOPY | CAPTUREBLT);

    std::unique_ptr<Gdiplus::Bitmap> img(Gdiplus::Bitmap::FromHBITMAP(bmp, nullptr));

    std::string out;
    bool encoded = false;
    std::string encodeErr;
    if (!img || img->GetLastStatus() != Gdiplus::Ok) {
        encodeErr = "位图创建失败";
    } else {
        IStream* stream = nullptr;
        if (CreateStreamOnHGlobal(nullptr, TRUE, &stream) != S_OK) {
            encodeErr = "内存流创建失败";
        } else {
            CLSID jpegClsid;
            if (!FindEncoderClsid(L"image/jpeg", jpegClsid)) {
                encodeErr = "未找到 JPEG 编码器";
            } else {
                Gdiplus::EncoderParameters params;
                params.Count = 1;
                params.Parameter[0].Guid = EncoderQuality;
                params.Parameter[0].Type = EncoderParameterValueTypeLong;
                params.Parameter[0].NumberOfValues = 1;
                ULONG quality = 80;
                params.Parameter[0].Value = &quality;

                Status st = img->Save(stream, &jpegClsid, &params);
                if (st == Ok) {
                    encoded = StreamToBytes(stream, out);
                    if (!encoded) encodeErr = "流内无图像数据";
                } else {
                    encodeErr = "Save 状态=" + std::to_string(static_cast<int>(st));
                }
            }
            stream->Release();
        }
    }

    SelectObject(mem, oldBmp);
    DeleteObject(bmp);
    DeleteDC(mem);
    ReleaseDC(nullptr, hdc);

    if (!encoded) {
        res.error = encodeErr.empty() ? "截图编码 JPEG 失败" : encodeErr;
        return res;
    }

    res.ok = true;
    res.jpeg = std::move(out);
    res.width = w;
    res.height = h;
    return res;
}

}  // namespace shot
