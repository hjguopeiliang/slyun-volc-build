#include "volc_bridge.h"
#include "logger.h"

#include "bytertc_engine.h"
#include "bytertc_room.h"

namespace volc {

namespace {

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
        } else if (state == bytertc::kRoomStateLeft) {
            owner->setState(S_IDLE, "已离开房间");
        }
    }
};

}  // namespace

Bridge::Bridge() = default;

Bridge::~Bridge() {
    runStop();
}

void Bridge::SetRuntimeDir(const std::wstring& dir) {
    runtimeDir_ = dir;
}

void Bridge::setState(State s, const std::string& msg) {
    {
        std::lock_guard<std::mutex> lk(mtx_);
        state_ = s;
        if (!msg.empty()) lastError_ = msg;
    }
    if (cb_) cb_(s, msg);
}

void Bridge::setError(const std::string& msg) {
    {
        std::lock_guard<std::mutex> lk(mtx_);
        state_ = S_ERROR;
        lastError_ = msg;
    }
    if (cb_) cb_(S_ERROR, msg);
}

void Bridge::PreloadDlls() {
    if (runtimeDir_.empty()) return;
    // 静态导入的强制 DLL（其余扩展 DLL 由 SDK 运行时按需加载）
    static const wchar_t* kForced[] = {
        L"openh264-4.dll",
        L"RTCFFmpeg.dll",
    };
    SetDllDirectoryW(runtimeDir_.c_str());
    for (const wchar_t* name : kForced) {
        std::wstring full = runtimeDir_ + L"\\" + name;
        HMODULE h = LoadLibraryW(full.c_str());
        if (!h) {
            logger::Write(logger::WARN, "预加载运行时 DLL 失败: " + std::string("(see log)"), "volc");
        }
    }
}

bool Bridge::Start(const appcfg::VolcCredential& cred, const appcfg::CaptureConfig& cap) {
    std::lock_guard<std::mutex> lk(mtx_);
    pendingCred_ = cred;
    pendingCap_ = cap;
    lastError_.clear();
    state_ = S_CONNECTING;

    if (cred.app_id.empty() || cred.room_id.empty() || cred.user_id.empty() || cred.token.empty()) {
        setError("凭证不完整");
        return false;
    }

    PreloadDlls();

    // 1. 创建引擎
    engineHandler_ = new EngineHandler(this);
    bytertc::EngineConfig engineConfig;
    engineConfig.app_id = cred.app_id.c_str();
    engine_ = bytertc::IRTCEngine::createRTCEngine(engineConfig, engineHandler_);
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

    bytertc::ScreenCaptureSourceInfo chosen;
    bool found = false;
    int count = sourceList->getCount();
    for (int i = 0; i < count; ++i) {
        bytertc::ScreenCaptureSourceInfo info = sourceList->getSourceInfo(i);
        if (info.type == bytertc::kScreenCaptureSourceTypeScreen) {
            chosen = info;
            found = true;
            if (info.primary_monitor) break;
        }
    }
    sourceList->release();
    if (!found) {
        setError("未找到可共享的屏幕");
        runStop();
        return false;
    }

    bytertc::ScreenCaptureParameters captureParams;
    captureParams.capture_mouse_cursor = bytertc::kMouseCursorCaptureStateOn;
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
    std::lock_guard<std::mutex> lk(mtx_);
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
        bytertc::IRTCEngine::destroyRTCEngine();
        engine_ = nullptr;
    }
    delete engineHandler_;
    delete roomHandler_;
    engineHandler_ = nullptr;
    roomHandler_ = nullptr;
    state_ = S_IDLE;
}

State Bridge::state() const {
    std::lock_guard<std::mutex> lk(mtx_);
    return state_;
}

std::string Bridge::lastError() const {
    std::lock_guard<std::mutex> lk(mtx_);
    return lastError_;
}

void Bridge::setStateCallback(std::function<void(State, const std::string&)> cb) {
    cb_ = std::move(cb);
}

}  // namespace volc
