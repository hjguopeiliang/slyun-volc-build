@echo off
chcp 65001 >nul
rem ============================================================
rem 火山引擎 RTC 客户端编译脚本（MSVC x64，必须 MSVC 匹配 ABI）
rem 前置：安装 Visual Studio 2022（含 C++ 桌面开发），
rem       在 "x64 Native Tools Command Prompt for VS 2022" 中执行本脚本。
rem SDK 放置：sdk\include\bytertc_*.h ；sdk\lib\x64\VolcEngineRTC.lib
rem 输出：build\slyun_volc.exe
rem ============================================================
setlocal

if not exist build mkdir build

set SRC=^
 src\main.cpp ^
 src\app.cpp ^
 src\webserver.cpp ^
 src\machine.cpp ^
 src\logger.cpp ^
 src\http_client.cpp ^
 src\app_config.cpp ^
 src\autostart.cpp ^
 src\volc_bridge.cpp ^
 src\screenshot.cpp

set INC=/Isdk\include /Isdk\include\rtc /Isrc\third_party

cl /nologo /std:c++17 /O2 /MT /W3 /EHsc /DNOMINMAX %INC% %SRC% ^
   /Fe:build\slyun_volc.exe /Fo:build\ ^
   /link wininet.lib ws2_32.lib advapi32.lib shell32.lib ole32.lib iphlpapi.lib psapi.lib bcrypt.lib gdiplus.lib gdi32.lib user32.lib

if errorlevel 1 (
    echo.
    echo 编译失败：请检查火山 SDK 头文件是否已放入 sdk\include\（SDK DLL 由运行时 LoadLibrary 动态加载，不链接导入库）
    exit /b 1
)

echo.
echo 编译成功：build\slyun_volc.exe
endlocal
