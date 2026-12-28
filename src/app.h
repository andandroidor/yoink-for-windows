#pragma once
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>
#include <ole2.h>
#include <olectl.h>
#include <commctrl.h>
#include <windowsx.h>
#include <string>
#include <vector>
#include <unordered_map>
#include "../resource.h"

namespace fdrag {

// ---- 应用版本（与 GitHub Release tag vX.Y.Z 保持一致） ----
constexpr const char* APP_VERSION = "1.0.6";
constexpr const wchar_t* APP_VERSION_W = L"1.0.6";

// ---- 自定义消息 ----
constexpr UINT WM_APP_DRAG_CONFIRMED = WM_APP + 2;
constexpr UINT WM_APP_DRAG_ENDED     = WM_APP + 3;
constexpr UINT WM_APP_REFRESH_SHELF  = WM_APP + 6;
constexpr UINT WM_APP_ANIM_TICK      = WM_APP + 7;
constexpr UINT WM_APP_TRAY           = WM_APP + 9;
constexpr UINT WM_APP_SHOW_SETTINGS  = WM_APP + 10;
constexpr UINT WM_APP_TOOLTIP_TICK   = WM_APP + 11;
constexpr UINT WM_APP_DONATE_IMAGE   = WM_APP + 12;
constexpr UINT WM_APP_THUMB_READY    = WM_APP + 13;
constexpr UINT WM_APP_THEME_REFRESH  = WM_APP + 14;
constexpr UINT WM_APP_UPDATE_RESULT  = WM_APP + 15;
constexpr UINT WM_APP_WEB_IMAGE_READY = WM_APP + 16;
constexpr UINT WM_APP_CACHE_REFRESH  = WM_APP + 17;

// ---- 定时器 ----
constexpr UINT_PTR IDT_DRAG_POLL = 1;
constexpr UINT_PTR IDT_ANIM      = 2;
constexpr UINT_PTR IDT_TOOLTIP   = 4;
constexpr UINT_PTR IDT_HIDE_CHECK = 5;
constexpr UINT_PTR IDT_THEME_CHECK = 7;

// ---- 菜单命令 ----
constexpr UINT IDM_TRAY_SHOW       = 2001;
constexpr UINT IDM_TRAY_HIDE       = 2002;
constexpr UINT IDM_TRAY_SETTINGS   = 2020;
constexpr UINT IDM_TRAY_EXIT       = 2021;

constexpr UINT IDM_ITEM_OPEN       = 2101;
constexpr UINT IDM_ITEM_COPY       = 2102;
constexpr UINT IDM_ITEM_RENAME     = 2103;
constexpr UINT IDM_ITEM_REMOVE     = 2104;
constexpr UINT IDM_ITEM_COPY_PATH  = 2105;

// ---- 设置窗口控件 ID ----
constexpr UINT IDC_THEME           = 3001;
constexpr UINT IDC_RUN_AT_LOGIN    = 3002;
constexpr UINT IDC_TRAY_ICON       = 3003;
constexpr UINT IDC_DOCK_EDGE       = 3005;
constexpr UINT IDC_WIDTH_SLIDER    = 3006;
constexpr UINT IDC_WIDTH_LABEL     = 3007;
constexpr UINT IDC_MARGIN_SLIDER   = 3008;
constexpr UINT IDC_MARGIN_LABEL    = 3009;
constexpr UINT IDC_KEEP_AFTER      = 3010;
constexpr UINT IDC_GROUP_FILES     = 3011;
constexpr UINT IDC_CHECK_UPDATE    = 3012;
constexpr UINT IDC_DONATE          = 3013;
constexpr UINT IDC_OK              = 3014;
constexpr UINT IDC_HEIGHT_MODE     = 3018;
constexpr UINT IDC_LANGUAGE        = 3019;
constexpr UINT IDC_CLEAR_CACHE     = 3020;

enum class ShelfHeightMode { Max = 0, Three = 1, Min = 2 };
enum class DockEdge { LeftTop = 0, LeftCenter = 1, LeftBottom = 2, RightTop = 3, RightCenter = 4, RightBottom = 5 };
enum class ThemeMode { Light = 0, Dark = 1, System = 2 };
enum class Language { Chinese = 0, English = 1 };

struct Settings {
    ShelfHeightMode heightMode = ShelfHeightMode::Three;
    DockEdge dock = DockEdge::RightCenter;
    bool groupMultipleFiles = true;
    int shelfWidth = 100;
    int shelfHeight = 300;
    int screenEdgeMargin = 5;
    int settingsVersion = 3;
    bool runAtLogin = false;
    bool showTrayIcon = true;
    bool keepItemAfterDragOut = true;
    ThemeMode theme = ThemeMode::Dark;
    Language language = Language::Chinese;
    long long lastUpdateCheck = 0; // Unix 秒，用于每天自动检查一次
};

struct UpdateInfo {
    std::wstring version;      // 例如 "v1.0.1"
    std::wstring downloadUrl;  // YoinkForWindows.exe 资产下载地址
    std::wstring releaseUrl;   // Release 页面地址
};

enum class UpdateResult {
    UpToDate = 0,
    Available = 1,
    CheckFailed = 2,
    ApplyFailed = 3,
    NoPermission = 4,
};

enum class ShelfItemKind { File = 0, Text = 1 };

struct ShelfItem {
    ShelfItemKind kind = ShelfItemKind::File;
    std::vector<std::wstring> paths;   // 仅 File 条目有效
    std::wstring displayName;          // File: 文件名 / Text: 首行摘要
    std::wstring textContent;          // 仅 Text 条目有效（完整纯文本）
};

struct ThemeColors {
    COLORREF shelfBg, shelfBorder, shelfText, shelfTextDim, divider,
             itemBg, itemHover, badgeBg, deleteBg, deleteFg;
};

struct AppState {
    HINSTANCE hInst = nullptr;
    HANDLE hSingleInstanceMutex = nullptr;
    HWND hwndHost = nullptr;
    HWND hwndMain = nullptr;
    HWND hwndSettings = nullptr;
    HWND hwndTooltip = nullptr;
    Settings settings;
    std::vector<ShelfItem> items;
    std::unordered_map<std::wstring, HICON> iconCache;

    bool dragWatcherStarted = false;
    bool dragging = false;
    bool oleDragDetected = false;
    DWORD pollThreadId = 0;
    POINT lastPollCursor{-1, -1};
    ULONGLONG lastMoveTick = 0;
    bool shelfVisible = false;
    bool animating = false;
    bool contextMenuOpen = false;
    ULONGLONG emptyHideLeaveStart = 0;
    int scrollY = 0;
    bool lastSystemDark = true;

    int animFrame = 0;
    RECT animFrom{};
    RECT animTo{};

    int hoverItem = -1;
    int hoverClose = -1;
    int hoverHeaderButton = -1; // 0=设置 1=清空
    POINT hoverPoint{-1, -1};
    int contextItem = -1;

    // 停靠目标的屏幕位置（用于停靠与滑入动画）
    RECT dockRect{};
    RECT hiddenRect{};
    MONITORINFO curMonitor{};
};

extern AppState g_app;

// ---- 通用工具 ----
std::wstring Utf8ToWide(const std::string& s);
std::string WideToUtf8(const std::wstring& s);
std::wstring NormalizePath(const std::wstring& p);
std::wstring FileNameOf(const std::wstring& p);
std::wstring TextSummaryLine(const std::wstring& text);
bool PathExists(const std::wstring& p);
std::wstring GetDataDir();
bool ReadFileUtf8(const std::wstring& path, std::string& out);
bool WriteFileUtf8Atomic(const std::wstring& path, const std::string& data);
void LoadSettings();
void SaveSettings();
void LoadItems();
void SaveItems();
void ApplyRunAtLogin(bool enable);
ThemeColors GetThemeColors();
bool IsDarkThemeActive();
HICON GetFileIcon(const std::wstring& path, bool large);
void ClearIconCache();
bool StartThumbnailLoader();
void StopThumbnailLoader();
void RequestThumbnail(const std::wstring& path);
void InvalidateThumbnail(const std::wstring& path);
void RequestThumbnailsForAllItems();
bool TakeReadyThumbnails();
const void* GetThumbnailData(const std::wstring& path, int& width, int& height);
void DrawThumbnailData(HDC dc, int x, int y, int size, const void* data, int width, int height);
void DrawIconCropped(HDC dc, int x, int y, int size, HICON icon);
std::wstring EllipsisMiddle(HDC dc, const std::wstring& text, int maxWidth);
void LogLine(const char* msg);
void DebugLog(const char* fmt, ...);
extern bool g_debugLog;
void PostHostMessage(UINT msg, WPARAM wp = 0, LPARAM lp = 0);

// ---- 模块入口 ----
bool StartDragWatcher();
void StopDragWatcher();
void PollOleDrag();

bool RegisterShelfWindowClass();
bool CreateShelfWindow();
bool CursorInShelf();
void RecomputeShelfRects();
void ShowShelf(bool animate);
void HideShelf(bool animate);
void ScheduleEmptyHideCheck();
void RefreshShelf();
void ShelfAddPaths(const std::vector<std::wstring>& paths);
void ShelfAddText(const std::wstring& text);
void PruneMissingItems();
void ShelfRemoveItem(int index);
void ShelfClear();
void ShelfDragOut(int index, DWORD keyState);
void ShelfShowContextMenu(int index, POINT pt);
void ShelfOpenContaining(int index);
void ShelfCopyToClipboard(int index);
void ShelfCopyFullPathToClipboard(int index);
void ShelfRename(int index);

void OpenSettingsWindow();
void OnSettingsChanged();

struct WebImageResult;
bool HasWebImageFormat(IDataObject* obj);
bool HandleWebImageDrop(IDataObject* obj);
void OnWebImageResult(WebImageResult* result);
void StopWebImageLoader();

extern UpdateInfo g_updateInfo;
void StartUpdateCheck(bool manual);
void OnUpdateResult(UpdateResult result, bool manual);
void ApplyAvailableUpdate();

void TrayInit();
void TrayUpdate();
void TrayShowMenu(POINT pt);
void TrayDestroy();

void ShowDonateWindow();

} // namespace fdrag
