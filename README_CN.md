[English](README.md) · [![Release](https://img.shields.io/github/v/release/andandroidor/yoink-for-windows)](https://github.com/andandroidor/yoink-for-windows/releases/latest)

![show](show.gif)

# Yoink For Windows

Windows 原生文件暂存区工具：拖放文件时在屏幕边缘弹出窄条暂存架，临时收纳文件，再拖到目标位置。使用 Win32 C++17 编写，不依赖 .NET 或第三方运行时。

---

## 功能特性

- **拖放即显示**：检测到系统 OLE 拖放（通过 `CLIPBRDWNDCLASS` 捕获轮询）时自动滑出暂存区，多屏环境下自动跟随鼠标所在显示器；空状态且鼠标离开 2 秒后自动收起。
- **网页图片暂存**：从浏览器拖入网页图片时，解析 `HTML Format` / `text/html` / `text/uri-list` / 图片直链并后台异步下载（支持 `data:image` 内联图片；无可用地址时回退到 `CF_DIBV5` / `CF_DIB` / `CF_BITMAP` 位图编码 PNG），保存到 `%LOCALAPPDATA%\YoinkForWindows\Images\`，按普通文件条目展示，可复制、重命名、打开所在位置或再拖出；松手瞬间先显示「下载中…」占位卡片，下载完成后自动原地替换为真实图片，失败则降级为 URL 文本卡片。多张图片合并为一组条目。
- **文字片段暂存**：支持从浏览器、编辑器、Office 等来源拖入纯文本（`CF_UNICODETEXT` / `CF_TEXT`，忽略 HTML/RTF），以不落盘的纯文本卡片展示，可复制文本或再拖出到编辑器/网页。
- **高清缩略图**：后台线程通过 `IShellItemImageFactory` 获取 256px 内容缩略图，GDI+ 高质量缩放并等比留白；图标回退到 `SHIL_JUMBO`，对透明留白过多的图标自动裁剪放大。
- **拖出集成 Shell**：使用 `SHCreateDataObject` + `SHDoDragDrop` 配合系统内置拖放源，保留「复制到 / 移动到 XXX」等原生提示；不勾选「从暂存区移出后保留条目」时，拖动过程中卡片仍可见，只有拖出暂存区并成功松手放置后才移除，取消或放回暂存区则保留。
- **条目操作**：打开所在位置、复制文件、复制完整路径、重命名、移出暂存区；支持多文件合并为一组、滚轮滚动浏览全部条目。
- **悬停提示**：悬停显示条目完整路径，按内容自适应宽高，自动避让屏幕边缘。
- **主题与外观**：白天 / 夜间 / 跟随系统，圆角与图标抗锯齿，六个停靠位置（左/右 × 上/中/下），暂存区高度三档（撑满工作区 / 3 个 / 最小 1 个）。
- **自动清理**：启动及运行期间定期检查，已删除的文件会自动从暂存区移出。

## v1.0.6 更新内容

- **网页图片暂存**：可直接从 Chrome/Edge/Firefox 拖入网页图片，松手瞬间显示「下载中…」占位卡片，下载完成后原地替换；无图片地址时回退到位图编码，落盘到 `Images\` 目录。
- **图片缓存管理**：设置 →「暂存区」显示 `Images\` 缓存总大小，并提供「清理缓存」按钮，仅删除未被当前条目引用的图片。
- **多屏跟随**：在另一块显示器发起拖放时，已显示的暂存区立即移动到当前鼠标所在显示器。
- **拖出移除时机**：不勾选「从暂存区移出后保留条目」时，拖动过程中保留卡片，拖出暂存区并成功松手放置后才移除。

## 目录结构

```
YoinkForWindows/
  build.bat             # MSVC x64 构建脚本
  app.rc                # 资源脚本（图标、PNG、manifest）
  resource.h            # 资源 ID
  app.manifest          # DPI 感知与 Win7+ 兼容性声明
  Assets/               # 应用图标、援助开发者二维码、顶栏/删除图标
  src/
    app.h / app.cpp           # 入口、全局状态、设置与条目持久化、托盘
    drag_watcher.cpp          # 系统拖放检测
    shelf_window.cpp          # 暂存区窗口、绘制、命中测试、拖入拖出、右键菜单、tooltip
    settings_window.cpp       # 设置窗口、关于页
    thumbnail.cpp             # 后台异步缩略图加载与高清图标绘制
    web_image.h / web_image.cpp # 网页图片 URL 解析、后台下载、位图转 PNG
    json.h                    # 轻量 JSON 解析/序列化
```

## 编译与运行

依赖：Visual Studio 2022 BuildTools（MSVC x64）与 Windows SDK。`build.bat` 通过 `vswhere` 自动探测最新 MSVC 工具集与 Windows SDK，无需手工修改路径。

在工程根目录执行：

```bat
build.bat
```

生成带版本号的 `YoinkForWindows-V<version>.exe`（版本号取自 `src/app.h` 的 `APP_VERSION`，当前为 [![Release](https://img.shields.io/github/v/release/andandroidor/yoink-for-windows)](https://github.com/andandroidor/yoink-for-windows/releases/latest)）。

## 设置、数据存储与旧版迁移

- 设置窗口分「通用」「暂存区」「关于」三页，修改即时生效并自动保存；「暂存区」页显示 `Images\` 图片缓存总大小与可清理大小，并提供「清理缓存」按钮删除未被暂存区引用的缓存图片。
- 数据目录：`%LOCALAPPDATA%\YoinkForWindows\`
  - `settings.json`：主题、开机启动、托盘图标、停靠位置、宽度、边距、高度档位等
  - `YoinkForWindows.json`：暂存条目列表（路径与显示名；纯文本条目使用 `"Kind": "Text"` 与 `"Text"` 字段，缺省 `Kind` 视为文件条目，兼容旧数据）
  - `Images\`：从网页拖入的图片落盘目录（已删除的文件由自动清理逻辑移出暂存区）
- 开机启动项：`HKCU\Software\Microsoft\Windows\CurrentVersion\Run\YoinkForWindows`

## 起源与致谢

本项目为独立实现的 Win32 原生工具，设计灵感来自 macOS 的 Yoink 与开源实现 Woink（`volkov-danil/woink`），与上述项目作者无关联或隶属关系。图形资源与代码仅用于本地个人使用与学习。

*感谢您在能力范围内通过Alipay捐赠开发者*

![qr](Assets/donate.png)
