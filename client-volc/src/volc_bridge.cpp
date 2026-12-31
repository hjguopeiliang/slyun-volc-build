#include "volc_bridge.h"
#include "logger.h"

#include "bytertc_engine.h"
#include "bytertc_room.h"

#include <vector>

namespace volc {

namespace {
std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return "";
    int len = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    std::string s(len, 0);
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], len, nullptr, nullptr);
    return s;
}
}

// 引擎回调：只关注错误与告警
class EngineHandler : public bytertc::IRTCEngineEventHandler {
public:
    explicit EngineHandler(Bridge* b) : owner(b) {}
    Bridge* owner;

    void onError(int err) override {
        std::string msg = "引擎错误 code=" + std::to_string(err);
        owner->setError(msg);
    }
    void onWarning(int warn) override {
        logger::Write(logger::WARN, "RTC 告警 warn=" + std::to_string(warn), "volc");
    }
};

// 房间回调：关注进房/离房状态
class RoomHandler : public bytertc::IRTCRoomEventHandler {
public:
    explicit RoomHandler(Bridge* b) : owner(b) {}
    Bridge* owner;

    void onRoomStateChangedWithReason(const char* room_id, const char* uid,
                                      bytertc::RoomState state,
                                      bytertc::RoomStateChangeReason reason) override {
        (void)room_id; (void)uid;
        if (state == bytertc::kRoomStateJoinSuccess) {
            owner->setState(S_ONLINE, "已加入房间");
        } else if (state == bytertc::kRoomStateJoinFailed) {
            owner->setError("进房失败 reason=" + std::to_string(static_cast<int>(reason)));
            // 进房失败：立即销毁半连接的引擎/房间，避免下一轮重试重复创建导致 SDK 挂起
            owner->teardown();
        } else if (state == bytertc::kRoomStateLeft) {
            owner->setState(S_IDLE, "已离开房间");
        }
    }
};

Bridge::Bridge() = default;

Bridge::~Bridge() {
    runStop();
}

void Bridge::SetRuntimeDir(const std::wstring& dir) {
    runtimeDir_ = dir;
}

void Bridge::setState(State s, const std::string& msg) {
    {
        std::lock_guard<std::recursive_mutex> lk(mtx_);
        state_ = s;
        if (!msg.empty()) lastError_ = msg;
    }
    if (cb_) cb_(s, msg);
}

void Bridge::setError(const std::string& msg) {
    {
        std::lock_guard<std::recursive_mutex> lk(mtx_);
        state_ = S_ERROR;
        lastError_ = msg;
    }
    if (cb_) cb_(S_ERROR, msg);
}

void Bridge::PreloadDlls() {
    if (runtimeDir_.empty()) return;
    // 静态强制加载的 DLL：openh264-4 / RTCFFmpeg；主库 VolcEngineRTC 在此一并 LoadLibrary，
    // 不再静态链接导入库（否则 exe 启动即被加载器拦截，无法先下载缺失依赖）。
    static const wchar_t* kForced[] = {
        L"openh264-4.dll",
        L"RTCFFmpeg.dll",
        L"VolcEngineRTC.dll"
    };
    SetDllDirectoryW(runtimeDir_.c_str());
    for (const wchar_t* name : kForced) {
        std::wstring full = runtimeDir_ + L"\\" + name;
        HMODULE h = LoadLibraryW(full.c_str());
        if (!h) {
            logger::Write(logger::WARN, "预加载运行时 DLL 失败: " + WideToUtf8(name) + " err=" + std::to_string(GetLastError()), "volc");
            continue;
        }
        if (std::wstring(name) == L"VolcEngineRTC.dll") sdkModule_ = h;
    }
    if (sdkModule_) ResolveSdk();
}

bool Bridge::ResolveSdk() {
    if (!sdkModule_) return false;
    // 火山 Windows SDK 导出为 MSVC 修饰名的 C++ 静态工厂，仅这两个符号需动态解析；
    // 其余引擎/房间方法均通过返回对象的虚表间接调用，不产生链接期导入。
    createEngineFn_ = GetProcAddress(sdkModule_,
        "?createRTCEngine@IRTCEngine@bytertc@@SAPEAV12@AEBUEngineConfig@2@PEAVIRTCEngineEventHandler@2@@Z");
    destroyEngineFn_ = GetProcAddress(sdkModule_,
        "?destroyRTCEngine@IRTCEngine@bytertc@@SAXXZ");
    return createEngineFn_ != nullptr && destroyEngineFn_ != nullptr;
}

bool Bridge::Start(const appcfg::VolcCredential& cred, const appcfg::CaptureConfig& cap) {
    std::lock_guard<std::recursive_mutex> lk(mtx_);
    // 先销毁上一轮可能残留的引擎/房间，保证重试从干净状态开始
    runStop();
    pendingCred_ = cred;
    pendingCap_ = cap;
    lastError_.clear();
    state_ = S_CONNECTING;

    if (cred.app_id.empty() || cred.room_id.empty() || cred.user_id.empty() || cred.token.empty()) {
        setError("凭证不完整");
        return false;
    }

    PreloadDlls();

    if (!sdkModule_ || !createEngineFn_ || !destroyEngineFn_) {
        setError("火山运行时 SDK 未就绪（VolcEngineRTC.dll 缺失或符号解析失败），等待重新下载");
        return false;
    }

    // 1. 创建引擎
    engineHandler_ = new EngineHandler(this);
    bytertc::EngineConfig engineConfig;
    engineConfig.app_id = cred.app_id.c_str();
    auto createEngineFn = reinterpret_cast<bytertc::IRTCEngine* (*)(const bytertc::EngineConfig&, bytertc::IRTCEngineEventHandler*)>(createEngineFn_);
    engine_ = createEngineFn(engineConfig, engineHandler_);
    if (!engine_) {
        setError("创建 RTC 引擎失败");
        runStop();
        return false;
    }

    // 2. 创建房间并设置回调
    roomHandler_ = new RoomHandler(this);
    room_ = engine_->createRTCRoom(cred.room_id.c_str());
    if (!room_) {
        setError("创建 RTC 房间失败");
        runStop();
        return false;
    }
    room_->setRTCRoomEventHandler(roomHandler_);

    // 3. 进房
    bytertc::UserInfo userInfo;
    userInfo.uid = cred.user_id.c_str();
    bytertc::RTCRoomConfig roomConfig;
    roomConfig.is_auto_publish_audio = false;
    roomConfig.is_auto_subscribe_audio = false;
    roomConfig.is_auto_subscribe_video = false;
    int joinRet = room_->joinRoom(cred.token.c_str(), userInfo, true, roomConfig);
    if (joinRet != 0) {
        setError("joinRoom 返回 " + std::to_string(joinRet));
        runStop();
        return false;
    }

    // 4. 编码参数（屏幕流）
    bytertc::VideoEncoderConfig videoConfig;
    videoConfig.width = cap.width;
    videoConfig.height = cap.height;
    videoConfig.frame_rate = cap.fps;
    videoConfig.max_bitrate = cap.bitrate;
    engine_->setVideoEncoderConfig(videoConfig);

    // 5. 选择主屏并开启屏幕采集
    bytertc::IScreenCaptureSourceList* sourceList = engine_->getScreenCaptureSourceList();
    if (!sourceList) {
        setError("获取屏幕源列表失败");
        runStop();
        return false;
    }

    // 枚举所有显示器源，按后台下发的 display_index 选屏；越界回退主屏，再回退第一个
    std::vector<bytertc::ScreenCaptureSourceInfo> screens;
    int count = sourceList->getCount();
    for (int i = 0; i < count; ++i) {
        bytertc::ScreenCaptureSourceInfo info = sourceList->getSourceInfo(i);
        if (info.type == bytertc::kScreenCaptureSourceTypeScreen) screens.push_back(info);
    }
    sourceList->release();
    if (screens.empty()) {
        setError("未找到可共享的屏幕");
        runStop();
        return false;
    }

    int chosenIdx = cap.display_index;
    if (chosenIdx < 0 || chosenIdx >= (int)screens.size()) {
        chosenIdx = 0;
        for (size_t i = 0; i < screens.size(); ++i) {
            if (screens[i].primary_monitor) { chosenIdx = (int)i; break; }
        }
    }
    bytertc::ScreenCaptureSourceInfo chosen = screens[chosenIdx];
    logger::Write(logger::INFO, "选择显示器 " + std::to_string(chosenIdx + 1) + "/" +
                  std::to_string((int)screens.size()) +
                  (chosen.primary_monitor ? "（主屏）" : ""), "volc");

    bytertc::ScreenCaptureParameters captureParams;
    captureParams.capture_mouse_cursor = bytertc::kMouseCursorCaptureStateOn;
    // 关闭共享屏幕上的高亮/录制边框（SDK 默认 enable_highlight=true）
    captureParams.highlight_config.enable_highlight = false;
    int capRet = engine_->startScreenVideoCapture(chosen, captureParams);
    if (capRet != 0) {
        setError("开启屏幕采集失败 code=" + std::to_string(capRet));
        runStop();
        return false;
    }

    // 6. 发布屏幕视频流（不发布音频）
    room_->publishStreamVideo(true);
    if (!cap.enable_audio) {
        engine_->stopAudioCapture();
    }

    state_ = S_ONLINE;
    lastError_.clear();
    if (cb_) cb_(S_ONLINE, "屏幕共享已开启");
    return true;
}

void Bridge::Stop() {
    std::lock_guard<std::recursive_mutex> lk(mtx_);
    runStop();
}

void Bridge::teardown() {
    std::lock_guard<std::recursive_mutex> lk(mtx_);
    runStop();
}

void Bridge::runStop() {
    if (room_) {
        room_->leaveRoom();
        room_->destroy();
        room_ = nullptr;
    }
    if (engine_) {
        engine_->stopScreenVideoCapture();
        if (destroyEngineFn_) {
            reinterpret_cast<void(*)()>(destroyEngineFn_)();
        }
        engine_ = nullptr;
    }
    delete engineHandler_;
    delete roomHandler_;
    engineHandler_ = nullptr;
    roomHandler_ = nullptr;
    state_ = S_IDLE;
}

State Bridge::state() const {
    std::lock_guard<std::recursive_mutex> lk(mtx_);
    return state_;
}

std::string Bridge::lastError() const {
    std::lock_guard<std::recursive_mutex> lk(mtx_);
    return lastError_;
}

void Bridge::setStateCallback(std::function<void(State, const std::string&)> cb) {
    cb_ = std::move(cb);
}

}  // namespace volc
