#pragma once
#include <string>

/** 开机自启（HKCU 注册表，无需管理员权限） */
namespace autostart {

std::wstring CurrentExePath();

bool IsRegistered();

/** 写入自启项，指向当前 exe */
bool Register();

bool Unregister();

}  // namespace autostart
