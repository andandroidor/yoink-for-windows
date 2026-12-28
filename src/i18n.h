#pragma once
#include "app.h"
#include <string>

namespace fdrag {

// 所有 UI 文案集中在此表中维护，中英文一一对应，避免遗漏与顺序错位。
#define FDRAG_STRINGS(X) \
    X(SettingsTitle, L"设置", L"Settings") \
    X(TabGeneral, L"通用", L"General") \
    X(TabShelf, L"暂存区", L"Shelf") \
    X(TabAbout, L"关于", L"About") \
    X(SectionAppearance, L"显示样式", L"Appearance") \
    X(LabelLanguage, L"语言", L"Language") \
    X(LanguageChinese, L"简体中文", L"Chinese") \
    X(LanguageEnglish, L"English", L"English") \
    X(ThemeLight, L"白天模式", L"Light") \
    X(ThemeDark, L"夜间模式", L"Dark") \
    X(ThemeSystem, L"跟随系统", L"System") \
    X(RunAtLogin, L"开机启动", L"Run at login") \
    X(ShowTrayIcon, L"显示托盘图标", L"Show tray icon") \
    X(SectionShelfHeight, L"暂存区高度", L"Shelf height") \
    X(HeightMax, L"最大（撑满工作区）", L"Maximum (fill workspace)") \
    X(HeightThree, L"3 个", L"3 items") \
    X(HeightMin, L"最小（1 个）", L"Minimum (1 item)") \
    X(SectionPosition, L"出现位置", L"Position") \
    X(DockLeftTop, L"屏幕左侧，偏上", L"Left of screen, top") \
    X(DockLeftCenter, L"屏幕左侧，居中", L"Left of screen, center") \
    X(DockLeftBottom, L"屏幕左侧，偏下", L"Left of screen, bottom") \
    X(DockRightTop, L"屏幕右侧，偏上", L"Right of screen, top") \
    X(DockRightCenter, L"屏幕右侧，居中", L"Right of screen, center") \
    X(DockRightBottom, L"屏幕右侧，偏下", L"Right of screen, bottom") \
    X(SectionShelfWidth, L"暂存区宽度", L"Shelf width") \
    X(SectionEdgeMargin, L"暂存区距离屏幕边缘宽度", L"Distance from screen edge") \
    X(KeepAfterDragOut, L"从暂存区移出后保留条目", \
      L"Keep item after dragging out (uncheck to remove after dropping outside the shelf)") \
    X(GroupMultipleFiles, L"多个文件合并为一组", L"Group multiple files") \
    X(SectionCache, L"图片缓存", L"Image cache") \
    X(CacheSizeFmt, L"缓存大小：%s", L"Cache size: %s") \
    X(CacheCleanableFmt, L"可清理：%s", L"Cleanable: %s") \
    X(ClearCache, L"清理缓存", L"Clear cache") \
    X(CacheClearedFmt, L"已清理 %s", L"Cleared %s") \
    X(CacheNothingToClean, L"暂无可清理的缓存", L"No cache to clean") \
    X(VersionFmt, L"版本 %s", L"Version %s") \
    X(CheckUpdate, L"检查更新", L"Check for updates") \
    X(CheckingButton, L"检查中…", L"Checking…") \
    X(StatusPrompt, L"点击「检查更新」获取最新版本", L"Click \"Check for updates\" for the latest version") \
    X(StatusChecking, L"正在检查更新…", L"Checking for updates…") \
    X(StatusUpToDate, L"已是最新版本", L"You're up to date") \
    X(StatusAvailableFmt, L"发现新版本 %s", L"New version available: %s") \
    X(StatusCheckFailed, L"检查失败，请检查网络连接", L"Check failed. Please check your network") \
    X(StatusApplyFailed, L"自动更新失败，已打开下载页", L"Update failed. Download page opened") \
    X(StatusNoPermission, L"目录不可写，请手动下载安装", L"Directory is read-only. Please install manually") \
    X(SupportDeveloper, L"援助开发者", L"Support developer") \
    X(TrayHideShelf, L"隐藏暂存区", L"Hide shelf") \
    X(TrayShowShelf, L"显示暂存区", L"Show shelf") \
    X(TraySettings, L"设置...", L"Settings...") \
    X(TrayExit, L"退出", L"Exit") \
    X(BadgeFile, L"文件", L"File") \
    X(ItemsSuffix, L" 个项目", L" items") \
    X(RenameTitle, L"重命名", L"Rename") \
    X(RenameNewName, L"新名称：", L"New name:") \
    X(Ok, L"确定", L"OK") \
    X(Cancel, L"取消", L"Cancel") \
    X(RenameFailed, L"重命名失败", L"Rename failed") \
    X(ErrInvalidName, L"名称不能为空，且不能包含 \\ 或 /。", L"The name cannot be empty or contain \\ or /.") \
    X(MenuOpenLocation, L"打开所在位置", L"Open file location") \
    X(MenuCopy, L"复制", L"Copy") \
    X(MenuCopyText, L"复制文本", L"Copy text") \
    X(MenuCopyPath, L"复制完整路径", L"Copy full path") \
    X(MenuRemove, L"移出暂存区", L"Remove from shelf") \
    X(MsgUpToDateFmt, L"当前已是最新版本 (%s)。", L"You are already using the latest version (%s).") \
    X(MsgCheckFailed, L"检查更新失败，请确认网络连接后重试。", \
      L"Failed to check for updates. Please check your network connection and try again.") \
    X(MsgNewVersionFmt, L"发现新版本 %s\r\n是否立即下载并自动更新？", \
      L"New version %s is available.\r\nDownload and update now?") \
    X(MsgNewVersionTitle, L"发现新版本", L"New version available") \
    X(MsgNoPermission, L"当前安装目录不可写，无法自动替换程序。\r\n已打开下载页面，请手动下载并覆盖安装。", \
      L"The install directory is read-only, so the program cannot be replaced automatically.\r\n" \
      L"The download page has been opened. Please download and install manually.") \
    X(MsgApplyFailed, L"自动更新失败，已恢复原程序。\r\n已打开下载页面，请手动下载并覆盖安装。", \
      L"Automatic update failed and the previous version was restored.\r\n" \
      L"The download page has been opened. Please download and install manually.") \
    X(MsgUpdateFailedTitle, L"更新失败", L"Update failed") \
    X(MsgRestartFailed, L"更新已完成，但自动重启失败，请手动重新启动程序。", \
      L"Update completed, but automatic restart failed. Please restart the program manually.") \
    X(MsgUpdateDoneTitle, L"更新完成", L"Update complete") \
    X(ErrInitWindow, L"初始化窗口失败", L"Failed to initialize window") \
    X(ErrDragWatcher, L"启动全局拖拽监听失败，请关闭其他同类工具后重试。", \
      L"Failed to start global drag monitoring. Please close similar tools and try again.")

enum class StrId {
#define FDRAG_ENUM(id, zh, en) id,
    FDRAG_STRINGS(FDRAG_ENUM)
#undef FDRAG_ENUM
    Count
};

const wchar_t* Tr(StrId id);
std::wstring TrFmt(StrId id, const std::wstring& arg);
std::wstring GroupDisplayName(size_t count);
std::wstring ItemDisplayName(const ShelfItem& item);

} // namespace fdrag
