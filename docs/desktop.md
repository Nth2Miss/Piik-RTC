# Piik-RTC 桌面端

桌面端是纯 **C++20 原生 Windows 客户端**（`desktop/cpp/`），采用 Win32 + Direct3D 11 + Direct2D 1.1 + DirectWrite 自绘，无 WebView2、无 .NET 运行时，闲置运行时内存约 48 MB，游戏共享时优先通过 WGC 显存直通 + GPU 硬件编码（NVENC / AMF / QSV）推流。

## 使用方式

1. 运行 `release/Piik-RTC-v<版本>.exe`（约 1 MB 单文件；火山、声网、即构原生运行时会在首次进入对应房间或开始共享时按需从官方 CDN 自动下载校验，也可在同级或 `%LOCALAPPDATA%\PiikRTC\native-<provider>` 目录预先放置运行库）。
2. 首次启动填写已部署的 Piik-RTC 服务器地址：
   - 生产环境使用 `https://`，本机调试可以使用 `http://localhost:3000`。
   - 若服务端启用了 HTTP Basic 认证，连接后会在客户端窗口内显示登录页，勾选「记住密码」后通过当前 Windows 账户 DPAPI 加密保存。
   - 若构建时内嵌了服务端地址，启动时会直接连接并锁定该地址：忽略 `config.json`、`--server` 参数和 `PIIK_SERVER_URL` 环境变量，右键菜单只显示锁定的服务器地址，同时写入 `%LOCALAPPDATA%\PiikRTC\server.lock`（更新后仍保持锁定）。
3. 未锁定服务器时，地址优先级为：`--server=` 启动参数 > `PIIK_SERVER_URL` 环境变量 > `%LOCALAPPDATA%\PiikRTC\config.json` 中已保存地址；右键菜单「服务器设置…」可切换服务器。
4. 在窗口内右键可打开菜单：「服务器设置… / 锁定地址」「清除保存的登录信息…」「重新加载」「检查更新…」「退出」。

## 检查与一键更新

桌面端入房时，版本须同时满足服务端的 `MIN_DESKTOP_VERSION` 和建房时的桌面端版本。即使未设置全局下限，桌面端 v2.0.2 也无法进入桌面端 v2.0.3 创建的房间。网页端可正常进入。仅发布桌面端修复时无需同步更新服务端。

- 支持自动与手动检查 GitHub Releases：优先走 `https://gh-proxy.org/`、`https://v4.gh-proxy.org/`、`https://v6.gh-proxy.org/`、`https://cdn.gh-proxy.org/` 四条代理线路，全部不可用时回退官方 GitHub 直连（`version.json`、GitHub API 与 `releases.atom`）。
- 发现新版本后点击「立即更新」会对上述四条代理线路并行测速并优先选择最快的节点下载新版 `Piik-RTC-v<版本>.exe`，代理均不可用时回退 GitHub 直连；校验 SHA-256（来自 GitHub Release `digest` 或清单），校验通过后自动启动新版并接管单实例锁，随后清理旧版可执行文件。
- 设置环境变量 `PIIK_DISABLE_UPDATE=1` 可跳过启动自动检查。

## 按需原生运行时（火山 / 声网 / 即构）

- 桌面端内置火山（`volc` / `volc2`）、声网（`agora`）、即构（`zego`）三家 C++ 原生 SDK 适配。
- 进入房间或开启共享前若本地尚未安装对应运行时，客户端会弹窗提示从各服务商官方 CDN（`portal.volccdn.com` / `download.agora.io` / `artifact-node.zego.cloud`）下载压缩包、校验固定 SHA-256，并仅提取所需的 64 位 DLL 至 `%LOCALAPPDATA%\PiikRTC\native-<provider>\<version>\`；也可在「共享与观看设置 → 原生共享组件」提前安装或重装。
- 设置页的「原生共享组件」统一管理火山、声网和即构运行库，支持查看状态、按需下载安装、重新安装和卸载。随客户端内置的组件只能使用，不能单独卸载。卸载正在使用的组件前客户端会先离开当前原生 RTC 连接。
- 声网与即构受其桌面 SDK 接口限制通过 BGRA 帧推送配合 GPU 硬编推流；火山支持 D3D11 纹理/NV12 零拷贝 GPU 直通。

## 构建与内嵌服务端地址

前置条件（Windows 10/11）：
- Visual Studio 2022 Build Tools（含 MSVC x64 C++ 工具链）
- CMake 3.20+ 与 Ninja
- Node.js 24+（运行构建脚本）

```bash
npm run desktop:dev             # 启动/复用本地服务，必要时编译并运行桌面端
npm run desktop:native:build    # 缓存火山/声网/即构官方原生 SDK（支持 --headers-only 仅拉取构建头文件）
npm run desktop:build           # 编译 C++ 桌面端并输出 release/Piik-RTC-v<版本>.exe
```

构建**内置固定服务端地址**的专属分发版本（与原 WebView2 版参数和锁定语义一致）：

```bash
npm run desktop:build:embed -- --server=https://piik.example.com
# 或通过 desktop:build 传入参数 / 环境变量 PIIK_DEFAULT_SERVER_URL
npm run desktop:build -- --server=https://piik.example.com
```

内嵌地址会通过编译宏 `PIIK_DEFAULT_SERVER_URL` 写入可执行文件，每次启动强制连接并写入 `%LOCALAPPDATA%\PiikRTC\server.lock` 锁定该地址。
