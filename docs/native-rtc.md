# 火山原生 SDK 测试分支

接入 Windows x64 火山 RTC `3.60.107.2100`。当前已完成本地编译、DLL 加载及适配层回归；尚未完成真实 Windows 与 Pad 的跨设备推拉流验收，不能据此认定首次低帧率已解决。

## 本地运行

需要 Windows、.NET 9 SDK 和 Visual Studio 2022 C++ x64 Build Tools。

```powershell
npm ci
npm run desktop:native:build
npm run desktop:dev
```

需要可复制的完整测试包时运行 `npm run desktop:build:native`，生成 `release/Piik-RTC-native-v<版本>.zip`（exe 和原生组件目录）以及 `release/native-volc-v<版本>.zip`（约22MiB）。此命令只生成本地文件，不触发线上发布。

`desktop:native:build` 从官方地址下载 SDK，校验固定 SHA-256 后编译 C ABI 桥接。第三方 SDK 和编译产物缓存在忽略目录中，不进入 Git。原生运行库复制到桌面构建目录和 `release/native-volc/`。

桌面端优先使用程序目录的 `native-volc/PiikVolc.dll`；没有随包分发时，可在进入火山房间前按需安装到 `%LOCALAPPDATA%\PiikRTC\native-volc\<版本>`。检测到组件后，`volc` 和 `volc2` 使用原生 RTC；未安装、安装失败或用户选择“暂不”时继续使用 Web SDK。开始共享时如果仍未安装，会再次提示。声网、即构保持原实现。两个火山应用继续使用各自服务端返回的 AppID/Token 和独立额度，AppKey 保留在服务端。

必须同时使用本分支网页资源；仅更新 exe、仍连接旧版网页，无法启用原生适配层。开发命令打开 `http://localhost:3000`，Pad 需连接同一服务的可访问地址。

诊断报告的 `app.sdk` 为 `volc-native 3.60.107.2100`，表示实际选择了原生适配层；普通用户的连接详情保持简洁。屏幕视频直接进入 SDK 原生采集、编码和发布，不经 Canvas 或 Web SDK 视频轨。其他供应商仍使用既有采集实现。

## 验收

1. 完全退出桌面端后冷启动，进入火山房间，Pad 网页提前进入同一房间。
2. 选择持续运动的视频/游戏窗口，1080p60、自动码率（16Mbps），先选择仅画面或程序声音，观察首次出画及稳定帧率。
3. 再共享一块静止的副屏，确认共享端预览有画面，且订阅端在 1~2 秒内出画，不需要移动鼠标或刷新页面。
4. 检查停止再共享、切换来源、退出释放；分别验证 `volc`、`volc2`。
5. 导出两端诊断，确认原生标识、实际发送帧率，以及 Pad 是否仍需重进房恢复。单元测试不能代替真实推拉流验收。

## 当前边界

- 原生视频默认使用桌面端 WGC 采集（`WgcCapture`，BGRA），通过 `pushExternalVideoFrame` 送入火山 SDK 编码和发布，屏幕与窗口走同一条采集链路；WGC 不可用或启动失败时自动回退到 SDK 内部采集。设置环境变量 `PIIK_NATIVE_INTERNAL=1` 可强制回退到 SDK 内部采集，用于对比和回滚。WGC 路径不经过 SDK 的窗口采集器，因此不会把源窗口置顶。
- 回退到 SDK 内部采集时，窗口采集器仍可能置顶源窗口；桌面端会恢复原来的前台窗口和层级，并对 SDK 的 USER32 导入表做限定范围的 IAT 修补：启动窗口采集后的 3 秒内，只对当前共享源窗口拦截 `BringWindowToTop`/`ShowWindow`/`SetWindowPos` 的置顶/恢复调用。该 hook 依赖 SDK 版本，升级 SDK 后需重新回归。
- 远端画面通过 SDK 的 I420 视频帧回调，经 WebView2 共享缓冲区交给网页用普通 HTML video 渲染；本地预览直接使用桌面端 WGC 采集的 BGRA 帧。外部视频源经 `pushExternalVideoFrame` 送入后不会可靠地触发 SDK 的本地视频 sink（实测会出现共享端预览黑屏而远端正常），因此预览不再依赖该回传；SDK 内部采集模式（`PIIK_NATIVE_INTERNAL=1` 或 WGC 不可用）仍回退到本地 sink。两者都不创建原生视频子窗口，因此共享控制条和连接详情等弹窗可以正常覆盖画面。WGC 外部视频的 CPU 占用和首帧时间尚未做真实设备验收。
- WGC 只在画面变化时产生帧。共享画面静止超过约 700ms 后，桌面端按 500ms 间隔重发最后一帧（时间戳使用进程级单调时钟），订阅端和本地预览因此不会长时间停在黑屏；原生适配层在订阅视频后同时请求一次关键帧。外部帧与推帧间隔不一致时 SDK 仍可能返回 `kReturnStatusVideoTimeStampWarning`，该警告不影响帧接收。
- 最小化窗口会出现在来源列表中并标记“已最小化”。开始共享时桌面端用 `SW_SHOWNOACTIVATE` 临时恢复窗口，把它放到 Piik 窗口后面（不抢前台），再交给 WGC 采集；停止共享后重新最小化。WGC 本身采不到最小化窗口，这一层是 host 侧 workaround；全屏游戏或恢复后不重绘的窗口仍可能黑屏。
- 支持系统声音、按程序采集程序声音，以及共享系统声音时排除指定语音软件。过滤模式由桌面端 WASAPI 组件采集 PCM，再通过 `pushScreenAudioFrame` 送入原生 SDK；未开启过滤时仍使用 SDK 内部采集。
- 原生统计只报告 SDK 提供的数据，不推断硬件编码状态。网页兼容新版原生 SDK 的主流发布事件，同时保留屏幕流订阅。
- 原生组件按官方“按需集成”清单只分发 `VolcEngineRTC.dll`、`RTCFFmpeg.dll`、`openh264-4.dll`、`libEGL.dll`、`libGLESv2.dll`、`pthreadVC2.dll`，未压缩约59.5MiB，压缩包约22MiB；主程序约7.4MiB。`effect.dll`、`bdaudioeffect-mt.dll` 及 VP8/FDK AAC/NICO/FFmpeg 音频扩展不再复制。
- 桌面端只在 Windows + `volc`/`volc2` 房间显示推荐安装提示：进房前的状态查询只读取本地安装信息，不等待 GitHub 版本清单，因此网络较差时不会卡在“列表变灰”；已安装或本次已获取过清单时弹窗询问，选择“暂不”仍可进房，之后点击“开始共享”时如果仍未安装会再次提示，共享设置里也保留手动安装入口。清单请求失败后进入 60 秒退避，避免反复卡住状态查询。房内优先通过 `gh-proxy.org` 请求 GitHub Release API，从 Release 说明中的版本信息读取 `native` 段；失败后尝试代理的 `version.json`，再回退官方 API 和直连清单。组件包优先通过 `v4.gh-proxy.org` 加速下载，失败回退 GitHub 直连；按清单中的大小和 SHA-256 校验后解压到 `%LOCALAPPDATA%\PiikRTC\native-volc\<版本>`，并清理旧版本。安装失败或跳过时回退 Web SDK。安装完成时如果媒体已经连接，会断开并重新连接一次以启用原生适配层。已安装组件的版本低于清单时，房间顶部会显示一行更新提醒，共享设置的原生组件面板也保留“更新到 <版本>”入口；更新只替换磁盘上的组件目录，当前进程已加载的 DLL 不会热替换，需要重启桌面端后生效。exe 同目录存在 `version.json` 和对应组件包时，会优先使用本地文件，便于本地构建测试。
- 发布工作流同时上传 exe、`native-volc-v<组件版本>.zip` 和 `version.json`。`npm run desktop:build:native` 仍生成 exe + `native-volc` 的离线包。自动更新只替换 exe；已经安装过原生组件的用户，exe 更新下载完成后会按同一版清单一并更新组件（更新进度里显示“正在更新火山原生组件”），未安装的用户不会因此下载组件。组件仍可在房间设置里单独安装或更新。
- 组件版本由 `desktop/native/PiikVolc/component-version.txt` 独立维护，只有 `PiikVolc.cpp`、火山 SDK 或桥接接口变化时才递增。仅应用层更新时 `native.version` 保持不变，已安装用户不会收到组件更新提示，也不需要重新下载约 22 MiB 运行时；发布清单里的 `native.file` 与实际组件包同名，下载地址仍指向本次应用版本的 Release。
- 原生进房和视频发布等待 SDK 状态确认，失败或超时会释放资源，不使用 Web 首次低帧率重发逻辑。

参考：[获取 SDK](https://docs.volcengine.com/docs/real-time-communication/rtc-get-sdk?lang=zh)、[PC 屏幕共享](https://docs.volcengine.com/docs/real-time-communication/pc-screen-sharing?lang=zh)、[Windows 升级指南](https://docs.volcengine.com/docs/real-time-communication/windows-client-upgrade?lang=zh)。
