#pragma once
#include <string>
#include <functional>
#include <mutex>
#include <windows.h>
#include "app_config.h"

namespace bytertc {
class IRTCEngine;
class IRTCRoom;
class IRTCEngineEventHandler;
class IRTCRoomEventHandler;
}

/**
 * 火山引擎 RTC 客户端封装：进房 + 屏幕共享。
 *
 * 说明：
 *  - Windows SDK 为 C++ 面向对象接口（bytertc 命名空间，虚表回调，MSVC ABI），
 *    必须用 MSVC 2017+ 编译，不能用 MinGW 直连；不链接导入库，运行时 LoadLibrary
 *    主库并按修饰名动态解析工厂函数，其余引擎/房间方法走虚表间接调用。
 *  - 运行时 DLL 由服务端下载到 exe 同目录；引擎创建前先把该目录加入 DLL 搜索路径，
 *    并预加载静态依赖 DLL。
 *  - 推流/进房/停止均在调用方（工作线程）执行；SDK 回调由 SDK 内部线程触发。
 */
namespace volc {

enum State {
    S_IDLE = 0,
    S_CONNECTING = 1,
    S_ONLINE = 2,
    S_ERROR = 3
};

class Bridge {
public:
    Bridge();
    ~Bridge();

    /** 运行时 DLL 所在目录（exe 同目录） */
    void SetRuntimeDir(const std::wstring& dir);

    /** 进房并开始屏幕共享；成功后置在线状态。失败返回 false，详见 lastError() */
    bool Start(const appcfg::VolcCredential& cred, const appcfg::CaptureConfig& cap);

    /** 停止屏幕共享、离开房间并销毁引擎 */
    void Stop();

    State state() const;
    std::string lastError() const;

    void setStateCallback(std::function<void(State, const std::string&)> cb);

private:
    void runStart();
    void runStop();
    /** 回调线程安全的资源销毁（加锁后调用 runStop） */
    void teardown();
    void setState(State s, const std::string& msg);
    void setError(const std::string& msg);
    void PreloadDlls();
    bool ResolveSdk();

    std::wstring runtimeDir_;

    bytertc::IRTCEngine* engine_ = nullptr;
    bytertc::IRTCRoom* room_ = nullptr;
    bytertc::IRTCEngineEventHandler* engineHandler_ = nullptr;
    bytertc::IRTCRoomEventHandler* roomHandler_ = nullptr;

    HMODULE sdkModule_ = nullptr;
    void* createEngineFn_ = nullptr;
    void* destroyEngineFn_ = nullptr;

    State state_ = S_IDLE;
    std::string lastError_;
    std::function<void(State, const std::string&)> cb_;
    mutable std::recursive_mutex mtx_;

    appcfg::VolcCredential pendingCred_;
    appcfg::CaptureConfig pendingCap_;

    friend class EngineHandler;
    friend class RoomHandler;
};

}  // namespace volc
