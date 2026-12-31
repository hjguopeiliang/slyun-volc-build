#pragma once
#include <string>

/**
 * 屏幕截图（GDI + GDI+，按后台下发的显示器序号采集）。
 * 仅用于服务端截图指令通道：收到 screenshot 指令后截取指定显示器并编码为 JPEG。
 */
namespace shot {

struct Result {
    bool ok = false;
    std::string jpeg;   // JPEG 二进制
    int width = 0;
    int height = 0;
    std::string error;
};

/** 初始化 GDI+（进程内一次，工作线程启动时调用） */
void Startup();
/** 关闭 GDI+ */
void Shutdown();

/**
 * 截取第 displayIndex 个显示器（从 0 开始，按 EnumDisplayMonitors 顺序）。
 * 越界/无效时回退到主屏，再回退到第一个显示器。
 */
Result Capture(int displayIndex);

}  // namespace shot
