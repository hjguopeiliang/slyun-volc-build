#include <windows.h>
#include <string>
#include "app.h"
#include "autostart.h"

int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR lpCmdLine, int) {
    std::wstring cmd = GetCommandLineW();
    bool debug     = cmd.find(L"--debug") != std::wstring::npos;
    bool uninstall = cmd.find(L"--uninstall") != std::wstring::npos;

    if (uninstall) {
        autostart::Unregister();
        return 0;
    }

    // 静默后台运行；同时内嵌本地调试 HTTP 服务（127.0.0.1:5870）。
    (void)lpCmdLine;
    return app::Run(debug);
}
