# ZuKizZ_MHY_Scanner

[![Windows Build](https://github.com/xiaoxuanzz/ZuKizZ_MHY_Scanner/actions/workflows/windows-build.yml/badge.svg)](https://github.com/xiaoxuanzz/ZuKizZ_MHY_Scanner/actions/workflows/windows-build.yml)
[![Version](https://img.shields.io/badge/version-1.0.8-blue.svg)](#)
[![Qt](https://img.shields.io/badge/Qt-6.8%20Widgets-41cd52.svg)](#)
[![C%2B%2B](https://img.shields.io/badge/C%2B%2B-23-00599c.svg)](#)
[![Platform](https://img.shields.io/badge/platform-Windows%2010%20%2F%2011%20x64-0078d4.svg)](#)
[![License](https://img.shields.io/badge/license-GPL--3.0-orange.svg)](LICENSE)

---

## 作者

| | |
| :--- | :--- |
| **作者** | **ZuKizZ** |
| **B 站** | **ZuKizZ** · <https://space.bilibili.com/521205099> |
| **咸鱼** | **ZuKizZ** |
| **项目** | <https://github.com/xiaoxuanzz/ZuKizZ_MHY_Scanner> |

> ### 本项目由 **ZuKizZ** 二改并维护，转载请保留作者信息。
>
> 免费开源，GPL-3.0，禁止商用。转载、分发、二次开发请保留本节作者署名与仓库地址。

---

## 项目简介

**ZuKizZ_MHY_Scanner** 是一款米哈游系游戏的**扫码登录**工具，基于 [DSVVA/MHY_Scanner](https://github.com/DSVVA/MHY_Scanner) 二改而来，作者 **ZuKizZ**，当前版本 **1.0.8**。

它的工作方式很直接：把手机端游戏弹出的登录二维码交给它，程序负责定位二维码 → 解析参数 → 换取登录票据 → 完成登录确认，最后把账号收进本地账号表。之后你想切号、想把某个账号设成默认、想让它盯着屏幕或盯着直播间等新二维码出现，都只需要点一下。

程序本体**不注入游戏进程、不读写游戏内存、不修改任何游戏文件**，只做「二维码 → 登录票据」这一段协议交互，作用范围限定在登录环节。

技术栈：C++23 / Qt 6 Widgets / OpenCV（Caffe 模型检测二维码）/ cpr（HTTP）/ nlohmann_json / OpenSSL / FFmpeg（直播流解码）/ WebView2（人机校验页面）/ vcpkg 管理依赖，MSVC 2022 构建，目标平台 Windows 10 / 11 x64。

## 功能特性

| 功能 | 说明 |
| :--- | :--- |
| **屏幕扫码登录** | DXGI 桌面复制截屏，OpenCV + Caffe 模型定位二维码并解码；超分模型补强，1080P / 1440P 下的小尺寸二维码也能稳定识别 |
| **直播流扫码** | FFmpeg 拉取直播间画面流并逐帧解码，从视频帧里搜二维码，适用于抢码场景 |
| **多账号表格管理** | 添加 / 删除 / 设为默认账号，账号表实时展示序号、UID、用户名、类型、状态、备注 |
| **账号状态自检** | 启动后逐条校验账号票据，状态列显示 `检测中` / `有效` / `失效` / `UID异常`，并按有效性着色 |
| **官服抢码两阶段** | 先解析游戏二维码拿到游戏侧票据，再换取 passport 二维码并完成登录确认，兼容 Panda 系游戏的登录链路 |
| **直播间输入归一化** | 输入框接受 B 站完整链接、App 分享文案、纯房间号三种形态，平台下拉自动跟随输入切换 |
| **直播间历史** | 最近使用的 5 条直播间 ID 自动保存，输入、点监视、关窗口时都会落盘，无需手动保存 |
| **启动即扫** | 勾选「启动时自动监视屏幕」，下次启动直接进入屏幕扫描状态 |
| **扫完即退** | 勾选「扫码成功后自动退出」，适合被其他程序调起、跑完即走的使用方式 |
| **自动二次确认** | 勾选「自动二次确认」，登录确认环节不再弹窗询问，直接完成 |
| **运行日志** | 分文件滚动日志写在 exe 同目录 `logs/log_YYYYMMDD_HHMMSS.txt`，扫码、拉流、确认的关键节点全部留痕 |
| **界面主题化** | 侧边栏 + 内容区布局，配色集中在 `Theme.hpp`，暖调大地色，换色只改一处 |

## 支持平台

| 游戏 | 官服 | BiliBili 服 |
| :--- | :---: | :---: |
| **崩坏3** | ✅ | ✅ |
| **原神** | ✅ | — |
| **崩坏：星穹铁道** | ✅ | — |
| **绝区零** | ✅ | — |

崩坏3 的 BiliBili 服走独立的 SDK 登录流程（`ServerType::BH3_BiliBili`），添加账号时按对应服务器类型保存即可，两套流程互不影响。

## 界面与使用说明

### 添加账号

启动 `ZuKizZ_MHY_Scanner.exe`，左侧边栏点 **添加账号**。在「添加账号」窗口里选择游戏与服务器，然后：

- **扫码方式**：窗口会展示二维码，用米游社 App 扫一扫并确认即可；
- **屏幕方式**：让手机端游戏弹出登录二维码，把二维码显示在屏幕上，回到主界面点 **监视屏幕**。

登录成功后账号立刻写入账号表，状态列先显示 `检测中`，自检完成转为 `有效`。

### 监视屏幕

在账号表里选中一个账号，点 **监视屏幕**。程序持续截屏并搜索屏幕上的二维码，识别到就用当前选中账号完成登录。按钮会变成 `监视屏幕中` 并高亮，再次点击停止。

### 监视直播间

1. 在 **直播平台** 下拉框里选平台；
2. 在 **直播间ID** 输入框里填直播间完整链接（如 `https://live.bilibili.com/12345`）或纯房间号 `12345`；
3. 点 **监视直播间**。程序拉流解码并搜索画面里的二维码，命中即登录。

输入框三种形态都吃：完整链接、App 分享出来的一整段文案、纯数字房间号。平台下拉会自动跟随输入内容切换，不用手动改。历史下拉里保留最近 5 条。

### 状态列含义

| 状态 | 含义 | 处理建议 |
| :--- | :--- | :--- |
| `检测中` | 正在校验该账号票据，尚未出结果 | 稍等即可，通常会在一两秒内变化 |
| `有效` | 票据校验通过，可直接用于登录 | 无需处理 |
| `失效` | 票据已过期，或被同账号在别处登录顶掉 | 删除该账号后重新添加 |
| `UID异常` | 服务端返回的 UID 与本地记录不一致，通常是账号数据被手工改过 | 删除后重新添加，别手改 `userinfo.json` |

### 其他

- **表格备注**：双击账号行最后一列的 **备注** 单元格即可编辑，回车或移开焦点保存，重启仍在。
- **设为默认账号**：选中账号后点侧边栏或账号管理里的 **设为默认账号**；配合「启动时自动监视屏幕」，下次启动直接用该账号开扫。
- **打开配置**：直接拉起配置文件所在目录，方便备份或查看。
- **账号数据位置**：`exe同目录/Config/userinfo.json`（含 Cookie / SToken，注意保管）；日志在 `exe同目录/logs/`。

## 目录结构

```
ZuKizZ_MHY_Scanner/
├── .github/workflows/
│   └── windows-build.yml       # CI：Windows 全自动构建 + Release 打包
├── 3rdparty/
│   ├── QR-Code-generator/      # 二维码生成（把二维码绘制到窗口里二次展示）
│   └── boost/                  # Base64.hpp 等轻量工具头
├── ScanModel/                  # Caffe 模型，运行时按相对路径读取，必须随 exe 分发
│   ├── detect.caffemodel       # 二维码区域检测模型
│   ├── detect.prototxt
│   ├── sr.caffemodel           # 超分辨率模型
│   └── sr.prototxt
├── cmake/
│   ├── build_QR-Code-generator.cmake
│   ├── build_cpr.cmake
│   ├── install_ffmpeg.cmake    # 自动下载并解压 FFmpeg shared 构建
│   └── install_nuget.cmake     # 拉取 WebView2 / WIL
├── doc/
│   ├── image/                  # 各游戏二维码示例图（1080P / 1440P）
│   ├── Cookie.md
│   └── salt.json
├── src/
│   ├── Core/                   # 与界面无关的核心逻辑
│   │   ├── ApiDefs.hpp         # 游戏类型 / 服务器类型 / 扫码结果枚举与常量
│   │   ├── AppLog.hpp          # 分文件日志，写入 exe 同目录 logs/
│   │   ├── BSGameSDK.hpp       # 崩坏3 BiliBili 服 SDK 交互
│   │   ├── MhyApi.hpp          # passport / 游戏登录接口封装
│   │   ├── LiveStreamLink.*    # 直播间链接解析、直播流地址获取
│   │   ├── QRScanner.*         # Caffe 二维码检测 + 解码
│   │   ├── ScreenScan.*        # 屏幕捕获与扫描循环
│   │   ├── ScreenShotDXGI.hpp  # DXGI 桌面复制截图
│   │   ├── ConfigDate.*        # 配置读写（Config/userinfo.json）
│   │   ├── CryptoKit.*         # 加解密与签名工具
│   │   ├── UrlQuery.hpp        # 二维码 URL 的 query 参数解析
│   │   ├── CookieParser.hpp    # Cookie 字符串解析
│   │   ├── CreateUUID.hpp      # 设备标识生成
│   │   ├── ScannerBase.hpp     # 扫描器公共基类
│   │   ├── compile_string.hpp  # 编译期字符串处理
│   │   ├── UtilString.hpp      # 字符串工具
│   │   └── TimeStamp.hpp       # 时间戳与签名
│   ├── UI/                     # Qt 界面层
│   │   ├── main.cpp            # 程序入口、崩溃兜底
│   │   ├── WindowMain.*        # 主窗口：侧边栏、账号表、监视屏幕 / 直播间
│   │   ├── WindowLogin.*       # 添加账号 / 扫码登录窗口
│   │   ├── WindowGeeTest.*     # 人机校验页面（WebView2 承载）
│   │   ├── QRCodeForScreen.*   # 屏幕扫码工作线程
│   │   ├── QRCodeForStream.*   # 直播流扫码工作线程
│   │   ├── WindowAbout.*       # 关于窗口
│   │   ├── AppDialog.*         # 统一弹窗封装
│   │   ├── Theme.hpp           # 配色与样式集中定义
│   │   ├── CheckItem.hpp       # 自绘复选框
│   │   └── UtilMat.hpp         # QImage ↔ cv::Mat、二维码绘制
│   └── Resources/              # 图标、qrc 资源、Windows 版本信息
├── tests/                      # 单元测试（core / gui / cookie / passport / stoken / ticket / streamlink / video）
├── triplets/
│   └── arm64-android.cmake     # Android 交叉编译 triplet（本发布版不涉及）
├── CMakeLists.txt
├── vcpkg.json                  # 依赖清单
└── LICENSE
```

运行时在 exe 同目录生成：

```
Config/userinfo.json    # 账号表与程序设置（含 Cookie / SToken，注意保管）
logs/log_*.txt          # 每次启动一个日志文件
```

## 编译方式

### 环境要求

| 组件 | 版本 / 说明 |
| :--- | :--- |
| Visual Studio 2022 | 需勾选「使用 C++ 的桌面开发」工作负载 |
| CMake | **3.26 及以上** |
| Qt 6 | Widgets 模块，CI 使用 6.8.0 `win64_msvc2022_64` |
| vcpkg | 管理 cpr / OpenCV / OpenSSL / WebView2 / nlohmann-json |
| FFmpeg | 配置阶段自动下载解压，无需手动准备 |
| WebView2 SDK | 配置阶段经 NuGet 拉取 |

工程使用 **C++23**，MSVC 编译选项包含 `/arch:AVX2 /utf-8`，因此需要支持 AVX2 的 CPU。Windows 专用，目标架构 x64。

### 1. 准备 vcpkg 与依赖

```bat
git clone https://github.com/microsoft/vcpkg.git C:\vcpkg
C:\vcpkg\bootstrap-vcpkg.bat
set VCPKG_BINARY_SOURCES=clear;files,C:\vcpkg-cache,readwrite
```

依赖已写在 `vcpkg.json`（`cpr` / `opencv[world,contrib]` / `openssl` / `webview2` / `nlohmann-json`），配置阶段由 vcpkg 自动安装。OpenCV 带 `contrib` 首次编译较久，上面的二进制缓存能显著加速后续构建。

### 2. 配置 CMake

```bat
cmake -B build -G "Visual Studio 17 2022" -A x64 ^
  -DCMAKE_BUILD_TYPE=Release ^
  -DCMAKE_TOOLCHAIN_FILE=C:/vcpkg/scripts/buildsystems/vcpkg.cmake ^
  -DVCPKG_TARGET_TRIPLET=x64-windows-static-md ^
  -DCMAKE_PREFIX_PATH=C:/Qt/6.8.0/msvc2022_64 ^
  -DCMAKE_INSTALL_PREFIX=install ^
  -DUNIT_TESTS=OFF ^
  -DDEV=OFF
```

- `CMAKE_PREFIX_PATH` 指向你自己的 Qt 安装根目录（`6.8.x/msvc2022_64` 这一段按实际版本改）。
- `VCPKG_TARGET_TRIPLET` 必须是 `x64-windows-static-md`，与 CI 保持一致，否则会去拉一套不同 ABI 的依赖。
- Qt 必须是 **msvc2022_64** 版本，MinGW 版无法与本工程链接。

### 3. 编译与打包

```bat
cmake --build build --config Release --parallel
cmake --install build --config Release
```

`cmake --install` 会把 exe、Qt 运行库、FFmpeg 运行库、Qt 平台插件（`plugins/platforms`、`plugins/styles`）以及整个 `ScanModel` 目录拷贝到 `install/ZuKizZ_MHY_Scanner_1.0.8/` —— 这个目录就是可以直接分发的内容。

### 选项说明

| 选项 | 作用 |
| :--- | :--- |
| `UNIT_TESTS=ON` | 额外构建 `tests/` 下的 gtest 用例 |
| `DEV=OFF` | 默认值，产出 WIN32 无控制台窗口的发布版 |
| `DEV=ON` | 保留控制台窗口，方便看输出 |

### 离线构建

```bat
set FM_FFMPEG_DIR=C:\ffmpeg-master-latest-win64-gpl-shared
```

设置该环境变量后，`cmake/install_ffmpeg.cmake` 会跳过下载，直接用已解压好的 FFmpeg shared 目录。

## 常见问题

### 编译不过

1. **`Could not find a package configuration file provided by "cpr"`**
   没带上 vcpkg 工具链。确认命令里有 `-DCMAKE_TOOLCHAIN_FILE=.../vcpkg.cmake`，且 `VCPKG_TARGET_TRIPLET` 与已安装的包一致（`x64-windows-static-md`）。换过 triplet 的话删掉 `build/` 与 vcpkg 里旧的 installed 目录重来。

2. **`C2039: "xxx": 不是 "std" 的成员` / 大量标准库报错**
   MSVC 版本太旧，缺 C++23 特性。把 Visual Studio 2022 更新到最新版（含最新 MSVC 工具集），并确认 `CMAKE_CXX_STANDARD=23` 生效。

3. **找不到 `Qt6Widgets` / `Qt6Config.cmake`**
   没设 `CMAKE_PREFIX_PATH`，或指向了 MinGW 版 Qt。改成 `.../msvc2022_64` 那一层，配置时用 `-DCMAKE_PREFIX_PATH=` 显式给出。

4. **配置阶段卡在要求下载 FFmpeg**
   网络访问 GitHub Releases 受阻。改用 `set FM_FFMPEG_DIR=<本地已解压目录>` 跳过下载；注意目录里必须有 `bin` / `lib` / `include` 三个子目录。

5. **`OpenCV` 相关符号找不到**
   vcpkg 装的 OpenCV 没开 `world` / `contrib` 特性。`vcpkg.json` 里已声明 `features: ["world", "contrib"]`，需要按该清单重装，别手动装一个精简版。

### 缺 dll

1. **启动报 `找不到 Qt6Core.dll`**
   直接运行 `build/` 下的 exe 就会这样。请走 `cmake --install`，在 `install/ZuKizZ_MHY_Scanner_1.0.8/` 里运行；或把 Qt 的 `bin` 目录加进 `PATH`。

2. **启动报 `找不到 avcodec-*.dll`（或其他 av* / sw* 依赖）**
   FFmpeg 运行库没拷过去。`cmake --install` 会自动拷贝；手动部署时把 `avcodec` / `avformat` / `avutil` / `swscale` / `swresample` 五个 dll 放到 exe 同目录。

3. **缺 `WebView2Loader.dll`，或人机校验页面一片空白**
   系统缺少 WebView2 运行时。安装 [Microsoft Edge WebView2 Runtime](https://developer.microsoft.com/microsoft-edge/webview2/) 后重启程序；Windows 11 一般已内置。

4. **`由于找不到 VCRUNTIME140.dll` / `VCRUNTIME140_1.dll`**
   安装 [Visual C++ 运行时库](https://aka.ms/vs/17/release/vc_redist.x64.exe)。

### 扫码失败

1. **屏幕上明明有二维码，但一直识别不到**
   确认二维码完整、未被弹窗遮挡、屏面上无强反光；屏幕缩放比例建议 100%，二维码显示尺寸不要小于 200×200 像素。高 DPI 下先关闭系统显示缩放再试，或直接把二维码窗口放大。

2. **报 `missing qr params` 之类的参数解析错误**
   二维码 URL 形态与预期不一致。本项目已改为 query 参数解析，兼容性比固定偏移好很多；仍有问题时打开 `logs/` 下当次的日志，里面记录了完整二维码内容与解析结果，可据此前置判断是链接形态特殊还是截取到了残缺二维码。

3. **`retcode=-502` 或登录确认阶段失败**
   确认环节的参数与当前接口对不上，通常是账号票据已过期。用 **删除账号** 删掉后重新添加一个，别在旧记录上反复重试。

4. **直播间点了监视但没有任何反应**
   直播间 ID 或链接解析失败。换成纯房间号再试；同时确认该直播间确实在直播、且画面里展示了二维码。日志里会记录直播流地址获取的结果，可先看这一步是否成功。

5. **扫码提示成功，但状态列仍是 `失效`**
   同一账号在别处被登录顶掉了。米哈游系账号同一时间只能保持一个有效会话，扫码后请不要在手机或其它设备上再登录同一账号。

6. **识别很慢，或一直在 `加载中`**
   首次识别要加载 Caffe 模型，冷启动会有短暂延迟；若长时间无响应，检查 `ScanModel/` 是否完整拷贝到 exe 同目录（缺模型会一直加载失败）。

## 免责声明

- 本项目**完全免费、开源**，遵循 **GPL-3.0** 许可发布。任何人不得将其用于商业用途，不得以本项目名义收费、售卖、捆绑推广。
- 本项目**仅供学习与研究**，用于理解网络协议交互、二维码图像识别与 Qt 桌面开发的工程实践。使用本项目产生的任何后果由使用者自行承担。
- 本项目不上传任何账号数据，所有账号信息仅保存在本机 `Config/userinfo.json`。
- **请不要把 `Config/userinfo.json`、`logs/` 下的日志、Cookie、SToken、MID、UID 或任何相关截图提交到仓库、Issue、讨论区或群聊。** 这些内容等同于账号凭证，一旦泄露账号即处于风险中；贴日志前请先自行脱敏。
- 本项目与米哈游（miHoYo / HoYoverse）、哔哩哔哩（BiliBili）均无隶属或合作关系，相关商标归其各自所有者。
- 本项目按「现状」提供，不附带任何明示或暗示的担保，包括但不限于适用性与特定用途适用性的担保。

## 作者与致谢

### 作者

**本项目由 ZuKizZ 二改并维护。**

- 作者：**ZuKizZ**
- B 站：**ZuKizZ** — <https://space.bilibili.com/521205099>
- 咸鱼：**ZuKizZ**
- 仓库：<https://github.com/xiaoxuanzz/ZuKizZ_MHY_Scanner>

### 上游与致敬

- [DSVVA/MHY_Scanner](https://github.com/DSVVA/MHY_Scanner) —— 本项目的最初来源，屏幕扫码的核心思路与 Caffe 模型均来自这里。
- [HonkaiScanner](https://github.com/HonkaiScanner) —— 扫码登录协议的早期探索。
- [BililiveRecorder/BililiveRecorder](https://github.com/BililiveRecorder/BililiveRecorder) —— 直播流地址解析的参考实现。
- [DGP-Studio/Snap.Hutao](https://github.com/DGP-Studio/Snap.Hutao) —— 米哈游接口与设备标识相关的参考。
- [nayuki/QR-Code-generator](https://github.com/nayuki/QR-Code-generator) —— 二维码生成库。
- Qt、OpenCV、FFmpeg、cpr、nlohmann/json、OpenSSL 等开源项目的维护者。

---

**如果这个项目对你有帮助，欢迎点个 Star ⭐ 支持一下，也欢迎在 B 站关注 ZuKizZ。**

你的 Star 是这个项目继续维护下去最直接的动力。
