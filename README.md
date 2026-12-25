![show](show.gif)

# Yoink For Windows

Windows 原生文件暂存区工具：拖放文件时在屏幕边缘弹出窄条暂存架，临时收纳文件，再拖到目标位置。使用 Win32 C++17 编写，不依赖 .NET 或第三方运行时。

A native file-shelf utility for Windows: drag a file anywhere and a slim shelf slides in at the screen edge to hold it temporarily until you drop it onto its final destination. Written in Win32 C++17 with no .NET or third-party runtime dependencies.

---

## 中文

### 功能特性

- **拖放即显示**：检测到系统 OLE 拖放（通过 `CLIPBRDWNDCLASS` 捕获轮询）时自动滑出暂存区，空状态且鼠标离开 2 秒后自动收起。
- **文字片段暂存**：支持从浏览器、编辑器、Office 等来源拖入纯文本（`CF_UNICODETEXT` / `CF_TEXT`，忽略 HTML/RTF），以不落盘的纯文本卡片展示，可复制文本或再拖出到编辑器/网页。
- **高清缩略图**：后台线程通过 `IShellItemImageFactory` 获取 256px 内容缩略图，GDI+ 高质量缩放并等比留白；图标回退到 `SHIL_JUMBO`，对透明留白过多的图标自动裁剪放大。
- **拖出集成 Shell**：使用 `SHCreateDataObject` + `SHDoDragDrop` 配合系统内置拖放源，保留「复制到 / 移动到 XXX」等原生提示。
- **条目操作**：打开所在位置、复制文件、复制完整路径、重命名、移出暂存区；支持多文件合并为一组、滚轮滚动浏览全部条目。
- **悬停提示**：悬停显示条目完整路径，按内容自适应宽高，自动避让屏幕边缘。
- **主题与外观**：白天 / 夜间 / 跟随系统，圆角与图标抗锯齿，六个停靠位置（左/右 × 上/中/下），暂存区高度三档（撑满工作区 / 3 个 / 最小 1 个）。
- **自动清理**：启动及运行期间定期检查，已删除的文件会自动从暂存区移出。

### 目录结构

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
    json.h                    # 轻量 JSON 解析/序列化
```

### 编译与运行

依赖：Visual Studio 2022 BuildTools（MSVC x64）与 Windows SDK。`build.bat` 通过 `vswhere` 自动探测最新 MSVC 工具集与 Windows SDK，无需手工修改路径。

在工程根目录执行：

```bat
build.bat
```

生成带版本号的 `YoinkForWindows-V<version>.exe`（版本号取自 `src/app.h` 的 `APP_VERSION`，当前为 `YoinkForWindows-V1.0.5.exe`）。

### 设置、数据存储与旧版迁移

- 设置窗口分「通用」「暂存区」「关于」三页，修改即时生效并自动保存。
- 数据目录：`%LOCALAPPDATA%\YoinkForWindows\`
  - `settings.json`：主题、开机启动、托盘图标、停靠位置、宽度、边距、高度档位等
  - `YoinkForWindows.json`：暂存条目列表（路径与显示名；纯文本条目使用 `"Kind": "Text"` 与 `"Text"` 字段，缺省 `Kind` 视为文件条目，兼容旧数据）
- 开机启动项：`HKCU\Software\Microsoft\Windows\CurrentVersion\Run\YoinkForWindows`

### 起源与致谢

本项目为独立实现的 Win32 原生工具，设计灵感来自 macOS 的 Yoink 与开源实现 Woink（`volkov-danil/woink`），与上述项目作者无关联或隶属关系。图形资源与代码仅用于本地个人使用与学习。

*感谢您在能力范围内通过Alipay捐赠开发者*

![qr](Assets/donate.png)

---

## English

### Overview & Features

Yoink For Windows is a Win32 C++17 file shelf: detect an OS drag operation, pop up a slim shelf at the screen edge, hold the files, and drag them out to their destination with native Shell feedback.

- **Show on drag**: polls OLE drag state via `CLIPBRDWNDCLASS` capture; auto-hides 2 seconds after the shelf becomes empty and the cursor leaves.
- **Plain text snippets**: drag plain text from browsers, editors or Office into text cards (`CF_UNICODETEXT` / `CF_TEXT`, HTML/RTF ignored) without creating temp files; copy the text or drag it back out to editors/web pages.
- **High-DPI thumbnails**: background STA thread using `IShellItemImageFactory` (256px) with GDI+ scaling, `SHIL_JUMBO` icon fallback, and transparent-padding crop for sparse icons.
- **Native drag-out**: `SHCreateDataObject` + `SHDoDragDrop` with the built-in Shell drop source for "Copy to / Move to ..." feedback.
- **Item actions**: Open containing folder, Copy, Copy full path, Rename, Remove; multi-file grouping and mouse-wheel scrolling.
- **Hover tooltip**: full path with adaptive size and screen-edge avoidance.
- **Appearance**: Light / Dark / System theme, anti-aliased rounded corners, six dock edges, three height modes (full work area / 3 items / 1 item).
- **Auto-prune**: missing files are removed from the shelf on startup and during periodic checks.

### Build

Requires Visual Studio 2022 BuildTools (MSVC x64) and Windows SDK. `build.bat` auto-detects the latest MSVC toolset and Windows SDK via `vswhere`, so no manual path setup is needed. Run `build.bat` from the project root to produce `YoinkForWindows-V<version>.exe` (version from `APP_VERSION` in `src/app.h`, currently `YoinkForWindows-V1.0.5.exe`).

Optional flags: `--preview` (load sample items without writing user data), `--dark` (force dark theme in preview), `--settings` (open settings on launch), `--log` (write diagnostics to `%TEMP%\YoinkForWindows_debug.log`).

### Settings & Data

Settings are grouped into three tabs: **通用 (General)**, **暂存区 (Shelf)**, **关于 (About)**; changes take effect immediately and are saved automatically. Data lives in `%LOCALAPPDATA%\YoinkForWindows\` (`settings.json`, `YoinkForWindows.json`), with the Run key `HKCU\Software\Microsoft\Windows\CurrentVersion\Run\YoinkForWindows`. Text items are stored with `"Kind": "Text"` and `"Text"` fields; entries without `Kind` are treated as file items for backward compatibility.

### Credits

This is an independent native Win32 implementation inspired by Yoink for macOS and the open-source project Woink (`volkov-danil/woink`); it is not affiliated with either project.

*If you are able to do so, please consider supporting the developer via a donation through Alipay.*

