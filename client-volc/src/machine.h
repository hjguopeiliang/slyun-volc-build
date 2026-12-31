#pragma once
#include <string>

/** 设备硬件信息采集（用于生成机器码） */
namespace machine {

    /** 计算机名（宽字符） */
    std::wstring ComputerName();

    /** 机器码：硬件特征摘要，32 位十六进制小写 */
    std::string MachineCode();

    /** 系统描述，例如 Windows 10 (Build 19045) */
    std::string OsDescription();

    /** 架构，例如 x64 */
    std::string Arch();

}  // namespace machine
