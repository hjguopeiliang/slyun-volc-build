# 火山引擎 RTC 客户端（slyun_volc）

> 火山渠道被控端。本工程为源码，**未编译验证**（交付环境无 MSVC 工具链）；桥接层接口签名已对照火山 Windows SDK 头文件核对，首次在 Windows 编译后仍需真机进房推流复测。

## 1. 功能

- 开机自启、静默后台运行，内嵌本地调试页 `http://127.0.0.1:5870`
- 启动自动注册 → 拉取依赖清单 → 心跳鉴权（失效自愈，清空本地凭证重注册）
- 按服务端下发的统一 `cred` 凭证进房，屏幕共享推流；按需推流（有观看租约才 start）
- 运行时 DLL 与 exe 同目录，首次启动按服务端 `channels.volc.dep.url` 下载解压
- 日志落 exe 同级目录，仅记录必要事件

## 2. 编译前置（必须 MSVC，不可用 MinGW）

火山 Windows SDK 为 C++ 面向对象接口（`bytertc` 命名空间，虚表回调，MSVC 2017+ ABI），无 C 导出符号，**必须用 MSVC 匹配 ABI 编译**，MinGW 无法直连其导入库。

1. 安装 Visual Studio 2022（含“使用 C++ 的桌面开发”）。
2. 解压火山 Windows SDK（3.60.108.2700 x64），把 `include/`、`lib/` 放到本工程 `sdk/` 下：
   ```
   client-volc/
   ├── sdk/
   │   ├── include/bytertc_engine.h ...
   │   └── lib/x64/VolcEngineRTC.lib
   ├── src/
   ├── CMakeLists.txt
   └── build.bat
   ```
3. 在 **x64 Native Tools Command Prompt for VS 2022** 中任选一种方式编译：
   - 直接脚本：`build.bat`
   - CMake：`cmake -B build -A x64 && cmake --build build --config Release`
4. 输出：`build/slyun_volc.exe`（静态链接 `/MT` 以减小体积）。

## 3. 运行时目录布局（与 exe 同目录）

```
slyun_volc.exe
├── VolcEngineRTC.dll 等运行时文件（由 dep-volc 运行时包解压而来）
├── state.json
└── 日志文件
```

## 4. 关键源码

| 文件 | 作用 |
| --- | --- |
| `src/volc_bridge.h/.cpp` | 火山引擎桥接层：创建引擎/房间、进房、主屏采集、发布屏幕流、退房销毁 |
| `src/app.cpp` | 注册/心跳/依赖/会话管理工作线程；解析统一 `cred` 凭证块 |
| `src/app_config.h/.cpp` | 本地状态持久化（`state.json`）、配置归一化 |
| `src/webserver.cpp` | 本地 5870 调试页（状态/注册/心跳/自启/依赖/日志） |
| 其余 `http_client/machine/autostart/logger` | 公共层：HTTP、机器码、自启、日志 |

## 5. 与服务端的接口约定

- 注册上报：`channel = "volc"`。
- 心跳响应读取 `cred`：`{ channel, app_id, room_id, user_id, token }`。
- 凭证由服务端 `VolcAccessToken` 签发（绑定 appID + roomID + userID，含发布/订阅权限）。
- 后台在「客户端下载 / 上传」为**火山渠道**单独配置客户端安装包与运行时依赖包。

## 6. 未验证 / 待复测项

- 桥接层进房、主屏枚举、屏幕采集与发布的真实回调时序，需在 Windows 真机复测。
- 火山 Web 观看端适配器（`server/web/rtc-adapters.js` 中 `VolcAdapter`）的事件名与渲染签名，需接入火山环境后对照官方文档核对。
- 音频默认不采集/不发布；如需麦克风音频，再在桥接层开启屏幕音频采集并在服务端 `capture.enable_audio` 放开。

## 7. 为什么必须在 Windows + MSVC 编译

火山 Windows SDK 的 `VolcEngineRTC.dll` 导出表共 497 个符号，**全部为 MSVC 修饰的 C++ 虚表接口**（形如 `?createRTCEngine@IRTCEngine@bytertc@@...@Z`），没有任何 `extern "C"` 裸导出；因此：

- 必须用 **MSVC（2017+）C++ 编译器**匹配其虚表/对象 ABI；
- MinGW、Linux 原生 g++、clang 的 GNU/Itanium ABI 与它不兼容，链接不到 `.lib`，也不能安全跨编译器调虚表；
- Linux 云主机上没有 MSVC、Windows SDK、UCRT 与 MSVC STL 头文件，无法在本机完成链接。

### 编译步骤（Windows）

1. 安装 Visual Studio 2022（或 Build Tools），勾选「使用 C++ 的桌面开发」。
2. SDK 头文件/导入库放到 `sdk/`（结构见第 2 节）。
3. 在 **x64 Native Tools Command Prompt for VS 2022** 执行 `build.bat`，产出 `build/slyun_volc.exe`。
