# Piik-RTC 桌面端

桌面端是纯 **C++20 原生 Windows 客户端**（`desktop/cpp/`），采用 Win32 + Direct3D 11 + Direct2D 1.1 + DirectWrite 自绘，无 WebView2、无 .NET 运行时，闲置运行时内存约 48 MB，游戏共享时优先通过 WGC 显存直通 + GPU 硬件编码（NVENC / AMF / QSV）推流。

## 使用方式

1. 运行 `release/Piik-RTC-v<版本>.exe`（火山房间需同级或 `%LOCALAPPDATA%\PiikRTC\native-volc` 目录中的 `VolcEngineRTC.dll` 等运行库）。
2. 首次启动填写已部署的 Piik-RTC 服务器地址：
   - 生产环境使用 `https://`，本机调试可以使用 `http://localhost:3000`。
   - 若服务端启用了 HTTP Basic 认证，连接后会在客户端窗口内显示登录页，勾选「记住密码」后通过当前 Windows 账户 DPAPI 加密保存。
   - 若构建时内嵌了服务端地址，启动时会直接连接并锁定该地址：忽略 `config.json`、`--server` 参数和 `PIIK_SERVER_URL` 环境变量，右键菜单只显示锁定的服务器地址，同时写入 `%LOCALAPPDATA%\PiikRTC\server.lock`（更新后仍保持锁定）。
3. 未锁定服务器时，地址优先级为：`--server=` 启动参数 > `PIIK_SERVER_URL` 环境变量 > `%LOCALAPPDATA%\PiikRTC\config.json` 中已保存地址；右键菜单「服务器设置…」可切换服务器。
4. 在窗口内右键可打开菜单：「服务器设置… / 锁定地址」「清除保存的登录信息…」「重新加载」「检查更新…」「退出」。

## 检查更新

- 支持自动与手动检查 GitHub Releases：优先走 `gh-proxy.org` / `v4.gh-proxy.org` / `gh-proxy.com` / `ghproxy.net` 代理线路，全部不可用时回退官方 GitHub API、`version.json` 与 `releases.atom`。
- 设置环境变量 `PIIK_DISABLE_UPDATE=1` 可跳过启动自动检查。

## 构建与内嵌服务端地址

前置条件（Windows 10/11）：
- Visual Studio 2022 Build Tools（含 MSVC x64 C++ 工具链）
- CMake 3.20+ 与 Ninja
- Node.js 24+（运行构建脚本）

```bash
npm run desktop:dev             # 启动/复用本地服务，必要时编译并运行桌面端
npm run desktop:native:build    # 下载并整理火山引擎原生 SDK 运行库
npm run desktop:build           # 编译 C++ 桌面端并输出 release/Piik-RTC-v<版本>.exe
```

构建**内置固定服务端地址**的专属分发版本（与原 WebView2 版参数和锁定语义一致）：

```bash
npm run desktop:build:embed -- --server=https://piik.example.com
# 或通过 desktop:build 传入参数 / 环境变量 PIIK_DEFAULT_SERVER_URL
npm run desktop:build -- --server=https://piik.example.com
```

内嵌地址会通过编译宏 `PIIK_DEFAULT_SERVER_URL` 写入可执行文件，每次启动强制连接并写入 `%LOCALAPPDATA%\PiikRTC\server.lock` 锁定该地址。
