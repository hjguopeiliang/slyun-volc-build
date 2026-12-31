cmake_minimum_required(VERSION 3.15)
project(SlyunMonitorVolc CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# 火山引擎 RTC SDK：解压后将 include/ 与 lib/ 放到 sdk/ 目录下
# sdk/include/bytertc_engine.h ...
# sdk/lib/x64/VolcEngineRTC.lib
include_directories(${CMAKE_CURRENT_SOURCE_DIR}/sdk/include)
include_directories(${CMAKE_CURRENT_SOURCE_DIR}/sdk/include/rtc)
include_directories(${CMAKE_CURRENT_SOURCE_DIR}/src/third_party)

link_directories(${CMAKE_CURRENT_SOURCE_DIR}/sdk/lib/x64)

add_executable(slyun_volc WIN32
    src/main.cpp
    src/app.cpp
    src/webserver.cpp
    src/machine.cpp
    src/logger.cpp
    src/http_client.cpp
    src/app_config.cpp
    src/autostart.cpp
    src/volc_bridge.cpp
    src/screenshot.cpp
)

target_link_libraries(slyun_volc
    VolcEngineRTC
    wininet
    ws2_32
    advapi32
    shell32
    ole32
    iphlpapi
    psapi
    bcrypt
    gdiplus
    gdi32
    user32
)

if(MSVC)
    # 必须使用 MSVC 匹配火山 C++ 虚表 ABI；静态链接运行时 /MT 减小体积
    target_compile_options(slyun_volc PRIVATE /W3 /EHsc /O2 /MT)
endif()
