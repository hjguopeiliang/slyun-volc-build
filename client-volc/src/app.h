#pragma once
#include <string>
#include "app_config.h"
#include "volc_bridge.h"

namespace app {

/** 后台/界面共享的运行状态快照 */
struct RuntimeStatus {
    bool registered = false;        // 是否已注册
    bool depReady = false;          //依赖是否已下载就绪
    std::string depVersion;         //已安装依赖版本
    bool autostart = false;         //是否已写入开机自启
    volc::State trtcState = volc::S_IDLE;
    std::string lastHeartbeat;      //最近一次心跳结果描述
    long long lastHeartbeatTime = 0;
    std::string lastError;          //最近一次 RTC / 业务错误描述
    std::string serverUrl;
    std::string deviceId;
    std::string machineCode;
};

/** 当前运行状态快照（线程安全） */
RuntimeStatus Status();

/** 路径信息（日志目录等，供 GUI 读取本地日志） */
const appcfg::Paths& GetPaths();

/** 启动后台工作线程（GUI 模式使用） */
void StartWorker();
/** 停止后台工作线程 */
void StopWorker();

// ---- GUI 手动动作（线程安全） ----
/** 清除本地凭证并重新注册 */
bool ActionRegister();
/** 立即上报一次心跳 */
bool ActionHeartbeat();
/** 强制重新下载依赖包 */
bool ActionDownloadDep();
/** 保存服务端地址 */
bool ActionSetServer(const std::string& url);
/** 开关开机自启 */
bool ActionSetAutostart(bool on);

/** 静默后台主流程；debug=true 分配控制台。内嵌本地调试 HTTP 服务。 */
int Run(bool debug);

}  // namespace app
