# Piik-RTC C++ 原生桌面端

`desktop/cpp/` 是无 WebView2、无 .NET 运行时的纯 C++20 Windows 原生客户端，目标：

- **游戏不卡**：WGC 显存采集 → D3D11 VideoProcessor GPU 缩放与 NV12 转换 → 优先以 `kVideoBufferTypeD3D11` 显存直通送入火山原生 SDK 硬编（NVENC / AMF / QSV），异常时自动回退至 BGRA 内存并记录原因；本地预览仅在窗口可见且处于观看自身时更新；进程内 WASAPI 音频采集替代独立 `PiikAudio.exe`。
- **低内存原生客户端**：采用 Win32 + Direct3D 11 + Direct2D 1.1 + DirectWrite 自绘，完整复刻当前网页端浅色/深色主题、渐变光晕、圆角卡片、阴影高光、矢量图标与中文 ClearType 排版，不是 ImGui 覆盖层。

## 构建

需要 Windows 10/11、Visual Studio 2022 C++ Build Tools（x64）、CMake 3.20+、Ninja。

如果尚未缓存火山原生 SDK，先运行：

```powershell
npm run desktop:native:build
```

然后编译 C++ 原生客户端：

```powershell
cmd /c "call `"C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat`" >nul && cmake -S desktop\cpp -B desktop\cpp\build -G Ninja -DCMAKE_BUILD_TYPE=Release && cmake --build desktop\cpp\build"
```

产物位于 `desktop\cpp\build\PiikNative.exe`（延迟加载 `VolcEngineRTC.dll`，运行时自动查找 `native-volc/` 目录或 `%LOCALAPPDATA%\PiikRTC\native-volc\<版本>`）。

## 与现有端的关系与边界

- 服务端 `server/` 无需修改，直接复用现有 REST API（WinHTTP + DPAPI 记住密码 + `screen_identity` Cookie 持久化）与 WebSocket 实时信令。
- 创建房间保持服务商顺序 `volc`、`volc2`、`agora`、`zego`，两个火山应用标“推荐”，预计剩余额度 `<= 500` 分钟时禁止新建。
- **火山引擎（`volc` / `volc2`）**：已内置延迟加载原生引擎接入，开箱即用。
- **声网（`agora`）/ 即构（`zego`）**：当前未内置对应 Windows C++ SDK 二进制包；进入非火山房间时会提示使用火山房间或网页端（后续可按同一插件模式扩展）。
- **验证状态**：已在本机编译、链接并启动验证；空载启动时实测 `PiikNative.exe` 体积 `0.85 MB`，`WorkingSet ≈ 80 MB`、`Private ≈ 63 MB`。真实游戏内 NVIDIA / AMD / Intel 多厂商硬编曲线、D3D11 纹理直通稳定性与高码率推拉流内存仍需在实机游戏场景验收（打开房间“连接详情”可查看编码路径、编码格式、编码耗时、帧率、CPU 与内存工作集，并可导出诊断 JSON）。
