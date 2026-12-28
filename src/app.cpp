#include "app.h"
#include "i18n.h"
#include "json.h"
#include "web_image.h"
#include <gdiplus.h>
#include <commoncontrols.h>
#include <algorithm>
#include <cstring>
#include <cmath>
#include <cstdio>
#include <cstdarg>
#include <ctime>

namespace fdrag {

AppState g_app;
bool g_debugLog = false;

using std::wstring;
using std::string;

// ==================== 工具函数 ====================

void LogLine(const char* msg) {
    OutputDebugStringA("[YoinkForWindows] ");
    OutputDebugStringA(msg);
    OutputDebugStringA("\n");
}

void DebugLog(const char* fmt, ...) {
    if (!g_debugLog) return;
    wchar_t dir[MAX_PATH] = {};
    GetTempPathW(MAX_PATH, dir);
    wchar_t path[MAX_PATH] = {};
    swprintf_s(path, L"%sYoinkForWindows_debug.log", dir);
    FILE* f = nullptr;
    if (_wfopen_s(&f, path, L"a") != 0 || !f) return;
    SYSTEMTIME st{};
    GetLocalTime(&st);
    fprintf(f, "[%02d:%02d:%02d.%03d] ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fprintf(f, "\n");
    fclose(f);
}

void PostHostMessage(UINT msg, WPARAM wp, LPARAM lp) {
    if (g_app.hwndHost) PostMessageW(g_app.hwndHost, msg, wp, lp);
}

wstring Utf8ToWide(const string& s) {
    if (s.empty()) return {};
    int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (n <= 0) return {};
    wstring w(static_cast<size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), &w[0], n);
    return w;
}

string WideToUtf8(const wstring& s) {
    if (s.empty()) return {};
    int n = WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0, nullptr, nullptr);
    if (n <= 0) return {};
    string u(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), &u[0], n, nullptr, nullptr);
    return u;
}

wstring NormalizePath(const wstring& p) {
    if (p.empty()) return {};
    wstring buf(MAX_PATH * 2, L'\0');
    DWORD n = GetFullPathNameW(p.c_str(), static_cast<DWORD>(buf.size()), &buf[0], nullptr);
    if (n == 0 || n >= buf.size()) return p;
    buf.resize(n);
    while (buf.size() > 3 && (buf.back() == L'\\' || buf.back() == L'/'))
        buf.pop_back();
    if (buf.size() == 2 && buf[1] == L':') buf.push_back(L'\\');
    std::transform(buf.begin(), buf.end(), buf.begin(), [](wchar_t c) {
        return (c >= L'A' && c <= L'Z') ? static_cast<wchar_t>(c - L'A' + L'a') : c;
    });
    return buf;
}

wstring FileNameOf(const wstring& p) {
    size_t pos = p.find_last_of(L"\\/");
    if (pos == wstring::npos) return p;
    // 盘符根目录结尾时取根本身
    if (pos + 1 == p.size()) return p;
    return p.substr(pos + 1);
}

bool PathExists(const wstring& p) {
    return GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES;
}

wstring GetDataDir() {
    wchar_t buf[MAX_PATH] = {};
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, buf)))
        return {};
    wstring dir = wstring(buf) + L"\\YoinkForWindows";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}

bool ReadFileUtf8(const wstring& path, string& out) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(h, &size) || size.QuadPart < 0 || size.QuadPart > 16 * 1024 * 1024) {
        CloseHandle(h);
        return false;
    }
    out.resize(static_cast<size_t>(size.QuadPart));
    DWORD read = 0;
    bool ok = ReadFile(h, &out[0], static_cast<DWORD>(out.size()), &read, nullptr);
    CloseHandle(h);
    if (!ok) return false;
    out.resize(read);
    if (out.size() >= 3 && static_cast<unsigned char>(out[0]) == 0xEF &&
        static_cast<unsigned char>(out[1]) == 0xBB && static_cast<unsigned char>(out[2]) == 0xBF)
        out.erase(0, 3);
    return true;
}

bool WriteFileUtf8Atomic(const wstring& path, const string& data) {
    wstring tmp = path + L".tmp";
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    bool ok = WriteFile(h, data.data(), static_cast<DWORD>(data.size()), &written, nullptr);
    CloseHandle(h);
    if (!ok || written != data.size()) return false;
    return MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
}

// 旧版 MyFileDrag 数据迁移：仅在目标文件不存在时复制，保留旧文件作为备份
static void MigrateLegacyData() {
    wchar_t buf[MAX_PATH] = {};
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_LOCAL_APPDATA, nullptr, 0, buf))) return;
    wstring oldDir = wstring(buf) + L"\\FileDrag";
    wstring newDir = GetDataDir();
    const struct { const wchar_t* from; const wchar_t* to; } files[] = {
        {L"\\settings.json", L"\\settings.json"},
        {L"\\FileDrag.json", L"\\YoinkForWindows.json"},
    };
    for (const auto& f : files) {
        wstring src = oldDir + f.from;
        wstring dst = newDir + f.to;
        if (!PathExists(src) || PathExists(dst)) continue;
        string raw;
        if (ReadFileUtf8(src, raw)) WriteFileUtf8Atomic(dst, raw);
    }
}

template <class E>
static E ParseEnum(const Json* j, const char* const* names, int count, E def) {
    if (!j) return def;
    if (j->type == Json::Type::String) {
        for (int i = 0; i < count; ++i)
            if (_stricmp(j->str.c_str(), names[i]) == 0) return static_cast<E>(i);
        return def;
    }
    if (j->type == Json::Type::Number) {
        int v = j->AsInt(-1);
        if (v >= 0 && v < count) return static_cast<E>(v);
    }
    return def;
}

void LoadSettings() {
    static const char* kHeightMode[] = {"Max", "Three", "Min"};
    static const char* kDock[] = {"LeftTop", "LeftCenter", "LeftBottom", "RightTop", "RightCenter", "RightBottom"};
    static const char* kTheme[] = {"Light", "Dark", "System"};
    static const char* kLanguage[] = {"Chinese", "English"};
    Settings& s = g_app.settings;
    string raw;
    if (ReadFileUtf8(GetDataDir() + L"\\settings.json", raw)) {
        Json j;
        if (JsonParser(raw).Parse(j) && j.type == Json::Type::Object) {
            s.heightMode = ParseEnum(j.Find("ShelfHeightMode"), kHeightMode, 3, s.heightMode);
            s.dock = ParseEnum(j.Find("DockEdge"), kDock, 6, s.dock);
            s.groupMultipleFiles = j.Find("GroupMultipleFiles") ? j.Find("GroupMultipleFiles")->AsBool(s.groupMultipleFiles) : s.groupMultipleFiles;
            s.shelfWidth = j.Find("ShelfWidth") ? j.Find("ShelfWidth")->AsInt(s.shelfWidth) : s.shelfWidth;
            s.shelfHeight = j.Find("ShelfHeight") ? j.Find("ShelfHeight")->AsInt(s.shelfHeight) : s.shelfHeight;
            s.screenEdgeMargin = j.Find("ScreenEdgeMargin") ? j.Find("ScreenEdgeMargin")->AsInt(s.screenEdgeMargin) : s.screenEdgeMargin;
            s.settingsVersion = j.Find("SettingsVersion") ? j.Find("SettingsVersion")->AsInt(s.settingsVersion) : s.settingsVersion;
            s.runAtLogin = j.Find("RunAtLogin") ? j.Find("RunAtLogin")->AsBool(s.runAtLogin) : s.runAtLogin;
            s.showTrayIcon = j.Find("ShowTrayIcon") ? j.Find("ShowTrayIcon")->AsBool(s.showTrayIcon) : s.showTrayIcon;
            s.keepItemAfterDragOut = j.Find("KeepItemAfterDragOut") ? j.Find("KeepItemAfterDragOut")->AsBool(s.keepItemAfterDragOut) : s.keepItemAfterDragOut;
            s.theme = ParseEnum(j.Find("Theme"), kTheme, 3, s.theme);
            s.language = ParseEnum(j.Find("Language"), kLanguage, 2, s.language);
            const Json* lastCheck = j.Find("LastUpdateCheck");
            if (lastCheck && lastCheck->type == Json::Type::String)
                s.lastUpdateCheck = _strtoi64(lastCheck->str.c_str(), nullptr, 10);
        }
    }
    s.shelfWidth = std::clamp(s.shelfWidth, 100, 360);
    s.screenEdgeMargin = std::clamp(s.screenEdgeMargin, 0, 100);
}

void SaveSettings() {
    static const char* kHeightMode[] = {"Max", "Three", "Min"};
    static const char* kDock[] = {"LeftTop", "LeftCenter", "LeftBottom", "RightTop", "RightCenter", "RightBottom"};
    static const char* kTheme[] = {"Light", "Dark", "System"};
    static const char* kLanguage[] = {"Chinese", "English"};
    const Settings& s = g_app.settings;
    Json j = Json::Object();
    j.obj.emplace_back("ShelfHeightMode", Json::String(kHeightMode[static_cast<int>(s.heightMode)]));
    j.obj.emplace_back("DockEdge", Json::String(kDock[static_cast<int>(s.dock)]));
    j.obj.emplace_back("GroupMultipleFiles", Json::Bool(s.groupMultipleFiles));
    j.obj.emplace_back("ShelfWidth", Json::Int(s.shelfWidth));
    j.obj.emplace_back("ShelfHeight", Json::Int(s.shelfHeight));
    j.obj.emplace_back("ScreenEdgeMargin", Json::Int(s.screenEdgeMargin));
    j.obj.emplace_back("SettingsVersion", Json::Int(3));
    j.obj.emplace_back("RunAtLogin", Json::Bool(s.runAtLogin));
    j.obj.emplace_back("ShowTrayIcon", Json::Bool(s.showTrayIcon));
    j.obj.emplace_back("KeepItemAfterDragOut", Json::Bool(s.keepItemAfterDragOut));
    j.obj.emplace_back("Theme", Json::String(kTheme[static_cast<int>(s.theme)]));
    j.obj.emplace_back("Language", Json::String(kLanguage[static_cast<int>(s.language)]));
    j.obj.emplace_back("LastUpdateCheck", Json::String(std::to_string(s.lastUpdateCheck)));
    string out;
    JsonEmit(out, j);
    out += '\n';
    WriteFileUtf8Atomic(GetDataDir() + L"\\settings.json", out);
}

wstring TextSummaryLine(const wstring& text) {
    size_t end = text.find_first_of(L"\r\n");
    wstring line = (end == wstring::npos) ? text : text.substr(0, end);
    size_t b = 0, e = line.size();
    while (b < e && (line[b] == L' ' || line[b] == L'\t')) ++b;
    while (e > b && (line[e - 1] == L' ' || line[e - 1] == L'\t')) --e;
    return line.substr(b, e - b);
}

void LoadItems() {
    g_app.items.clear();
    string raw;
    if (!ReadFileUtf8(GetDataDir() + L"\\YoinkForWindows.json", raw)) return;
    Json j;
    if (!JsonParser(raw).Parse(j) || j.type != Json::Type::Array) return;
    for (const auto& e : j.arr) {
        if (e.type != Json::Type::Object) continue;
        ShelfItem item;
        const Json* kind = e.Find("Kind");
        if (kind && kind->type == Json::Type::String && kind->str == "Text") {
            const Json* txt = e.Find("Text");
            if (!txt || txt->type != Json::Type::String || txt->str.empty()) continue;
            item.kind = ShelfItemKind::Text;
            item.textContent = Utf8ToWide(txt->str);
            const Json* name = e.Find("DisplayName");
            item.displayName = name ? Utf8ToWide(name->AsString()) : TextSummaryLine(item.textContent);
            if (item.displayName.empty()) item.displayName = TextSummaryLine(item.textContent);
            g_app.items.push_back(std::move(item));
            continue;
        }
        const Json* paths = e.Find("Paths");
        if (paths && paths->type == Json::Type::Array) {
            for (const auto& p : paths->arr)
                if (p.type == Json::Type::String) item.paths.push_back(Utf8ToWide(p.str));
        }
        const Json* name = e.Find("DisplayName");
        item.displayName = name ? Utf8ToWide(name->AsString()) : (item.paths.empty() ? L"" : FileNameOf(item.paths[0]));
        if (!item.paths.empty()) g_app.items.push_back(std::move(item));
    }
}

void SaveItems() {
    Json arr = Json::Array();
    for (const auto& item : g_app.items) {
        Json o = Json::Object();
        Json paths = Json::Array();
        for (const auto& p : item.paths) paths.arr.push_back(Json::String(WideToUtf8(p)));
        o.obj.emplace_back("Paths", std::move(paths));
        o.obj.emplace_back("DisplayName", Json::String(WideToUtf8(item.displayName)));
        if (item.kind == ShelfItemKind::Text) {
            o.obj.emplace_back("Kind", Json::String("Text"));
            o.obj.emplace_back("Text", Json::String(WideToUtf8(item.textContent)));
        }
        arr.arr.push_back(std::move(o));
    }
    string out;
    JsonEmit(out, arr);
    out += '\n';
    WriteFileUtf8Atomic(GetDataDir() + L"\\YoinkForWindows.json", out);
}

void ApplyRunAtLogin(bool enable) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS)
        return;
    RegDeleteValueW(key, L"MyFileDrag"); // 清理旧版启动项
    if (enable) {
        wchar_t exe[MAX_PATH] = {};
        GetModuleFileNameW(g_app.hInst, exe, MAX_PATH);
        wstring cmd = L"\"" + wstring(exe) + L"\"";
        RegSetValueExW(key, L"YoinkForWindows", 0, REG_SZ, reinterpret_cast<const BYTE*>(cmd.c_str()),
                       static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t)));
    } else {
        RegDeleteValueW(key, L"YoinkForWindows");
    }
    RegCloseKey(key);
}

bool IsDarkThemeActive() {
    if (g_app.settings.theme == ThemeMode::Light) return false;
    if (g_app.settings.theme == ThemeMode::Dark) return true;
    HKEY key = nullptr;
    DWORD light = 0, size = sizeof(DWORD);
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", 0, KEY_QUERY_VALUE, &key) == ERROR_SUCCESS) {
        if (RegQueryValueExW(key, L"AppsUseLightTheme", nullptr, nullptr, reinterpret_cast<BYTE*>(&light), &size) != ERROR_SUCCESS)
            light = 0;
        RegCloseKey(key);
        return light == 0;
    }
    return true;
}

ThemeColors GetThemeColors() {
    bool dark = IsDarkThemeActive();
    // 与原版 App.axaml 的 Dark / Light 资源字典配色一致（半透明叠加后的近似值）
    if (dark) return {RGB(0x24,0x24,0x27), RGB(104,104,106), RGB(255,255,255), RGB(208,208,208),
                      RGB(80,80,82), RGB(80,80,82), RGB(104,104,106), RGB(90,90,92),
                      RGB(22,22,24), RGB(255,255,255)};
    return {RGB(0xF5,0xF5,0xF5), RGB(163,163,163), RGB(0x1A,0x1A,0x1A), RGB(0x44,0x44,0x44),
            RGB(205,205,205), RGB(0xEE,0xEE,0xEE), RGB(0xDD,0xDD,0xDD), RGB(0xE0,0xE0,0xE0),
            RGB(90,90,90), RGB(255,255,255)};
}

HICON GetFileIcon(const wstring& path, bool large) {
    wstring key = (large ? L"L:" : L"S:") + NormalizePath(path);
    auto it = g_app.iconCache.find(key);
    if (it != g_app.iconCache.end()) return it->second;
    SHFILEINFOW sfi{};
    UINT flags = SHGFI_ICON | SHGFI_SYSICONINDEX |
                 (large ? SHGFI_LARGEICON : SHGFI_SMALLICON);
    bool exists = PathExists(path);
    DWORD attrs = exists ? 0 : FILE_ATTRIBUTE_NORMAL;
    // 仅当文件不存在时按扩展名推断；存在时让 Shell 读取真实内嵌图标
    if (!exists) flags |= SHGFI_USEFILEATTRIBUTES;
    if (!SHGetFileInfoW(path.c_str(), attrs, &sfi, sizeof(sfi), flags)) {
        SHGetFileInfoW(path.c_str(), FILE_ATTRIBUTE_NORMAL, &sfi, sizeof(sfi),
                       flags | SHGFI_USEFILEATTRIBUTES);
    }
    HICON icon = sfi.hIcon;
    // 大图标优先从 Shell 图像列表取最大可用版本（JUMBO→EXTRALARGE→LARGE），
    // 再统一绘制到 64x64；文件内嵌图标很小时也不会只剩一个小点
    if (large) {
        static const int kinds[] = {SHIL_JUMBO, SHIL_EXTRALARGE, SHIL_LARGE};
        for (int kind : kinds) {
            IImageList* il = nullptr;
            if (FAILED(SHGetImageList(kind, IID_PPV_ARGS(&il))) || !il) continue;
            HICON hi = nullptr;
            HRESULT hr = il->GetIcon(sfi.iIcon, ILD_TRANSPARENT, &hi);
            il->Release();
            if (SUCCEEDED(hr) && hi) {
                if (icon) DestroyIcon(icon);
                icon = hi;
                break;
            }
        }
    }
    if (!icon) {
        SHGetFileInfoW(L"*", FILE_ATTRIBUTE_NORMAL, &sfi, sizeof(sfi),
                       SHGFI_ICON | (large ? SHGFI_LARGEICON : SHGFI_SMALLICON) | SHGFI_USEFILEATTRIBUTES);
        icon = sfi.hIcon;
    }
    g_app.iconCache[key] = icon;
    return icon;
}

void ClearIconCache() {
    for (auto& kv : g_app.iconCache)
        if (kv.second) DestroyIcon(kv.second);
    g_app.iconCache.clear();
}

wstring EllipsisMiddle(HDC dc, const wstring& text, int maxWidth) {
    if (maxWidth <= 10) return {};
    SIZE sz{};
    GetTextExtentPoint32W(dc, text.c_str(), static_cast<int>(text.size()), &sz);
    if (sz.cx <= maxWidth) return text;
    const wstring ell = L"\u2026";
    SIZE esz{};
    GetTextExtentPoint32W(dc, ell.c_str(), 1, &esz);
    int budget = maxWidth - esz.cx;
    if (budget <= 0) return ell;
    int lo = 0, hi = static_cast<int>(text.size());
    while (lo < hi) {
        int mid = (lo + hi + 1) / 2;
        SIZE s{};
        GetTextExtentPoint32W(dc, text.c_str(), mid, &s);
        if (s.cx <= budget) lo = mid; else hi = mid - 1;
    }
    int head = lo / 2;
    int tail = lo - head;
    return text.substr(0, head) + ell + text.substr(text.size() - tail);
}

// ==================== 托盘 ====================

static NOTIFYICONDATAW g_nid{};
static bool g_trayAdded = false;

void TrayInit() {
    g_nid.cbSize = sizeof(NOTIFYICONDATAW);
    g_nid.hWnd = g_app.hwndHost;
    g_nid.uID = 1;
    g_nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    g_nid.uCallbackMessage = WM_APP_TRAY;
    g_nid.hIcon = LoadIconW(g_app.hInst, MAKEINTRESOURCE(IDI_APP));
    wcscpy_s(g_nid.szTip, L"Yoink For Windows");
    TrayUpdate();
}

void TrayUpdate() {
    if (g_app.settings.showTrayIcon) {
        if (!g_trayAdded) {
            Shell_NotifyIconW(NIM_ADD, &g_nid);
            g_trayAdded = true;
        } else {
            Shell_NotifyIconW(NIM_MODIFY, &g_nid);
        }
    } else if (g_trayAdded) {
        Shell_NotifyIconW(NIM_DELETE, &g_nid);
        g_trayAdded = false;
    }
}

void TrayDestroy() {
    if (g_trayAdded) {
        Shell_NotifyIconW(NIM_DELETE, &g_nid);
        g_trayAdded = false;
    }
    if (g_nid.hIcon) DestroyIcon(g_nid.hIcon);
}

void TrayShowMenu(POINT pt) {
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, g_app.shelfVisible ? MF_STRING : MF_GRAYED, IDM_TRAY_HIDE, Tr(StrId::TrayHideShelf));
    AppendMenuW(menu, g_app.shelfVisible ? MF_GRAYED : MF_STRING, IDM_TRAY_SHOW, Tr(StrId::TrayShowShelf));
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, IDM_TRAY_SETTINGS, Tr(StrId::TraySettings));
    AppendMenuW(menu, MF_STRING, IDM_TRAY_EXIT, Tr(StrId::TrayExit));
    // 临时显示 1x1 屏幕外宿主窗口，确保托盘菜单可获得前台并随外部点击关闭
    SetWindowPos(g_app.hwndHost, HWND_TOPMOST, -10, -10, 1, 1, SWP_SHOWWINDOW);
    SetForegroundWindow(g_app.hwndHost);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, g_app.hwndHost, nullptr);
    ShowWindow(g_app.hwndHost, SW_HIDE);
    PostMessageW(g_app.hwndHost, WM_NULL, 0, 0);
    DestroyMenu(menu);
}

// ==================== 宿主窗口消息循环 ====================

static ULONGLONG g_hideCheckStart = 0;
constexpr ULONGLONG EMPTY_HIDE_DELAY_MS = 2000;

// 空暂存区 + 鼠标离开满 2 秒后自动收起（拖放结束、删除最后一条、清空统一入口）
void ScheduleEmptyHideCheck() {
    if (!g_app.hwndHost || !g_app.shelfVisible || !g_app.items.empty()) return;
    g_hideCheckStart = GetTickCount64();
    g_app.emptyHideLeaveStart = 0;
    // 定时器必须挂在 hwndHost：IDT_HIDE_CHECK 的 WM_TIMER 由 HostWndProc 处理
    KillTimer(g_app.hwndHost, IDT_HIDE_CHECK);
    SetTimer(g_app.hwndHost, IDT_HIDE_CHECK, 100, nullptr);
}

static LRESULT CALLBACK HostWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_APP_DRAG_CONFIRMED: {
            DebugLog("DragConfirmed shelfVisible=%d", g_app.shelfVisible ? 1 : 0);
            KillTimer(hwnd, IDT_HIDE_CHECK);
            g_app.emptyHideLeaveStart = 0;
            g_app.dragging = true;
            // 已显示时不重播滑入动画，但要跟随当前鼠标所在显示器：
            // 多屏环境下若之前在副屏显示且暂存区非空（不会自动隐藏），
            // 切回主屏拖拽时窗口会留在副屏导致"看不到暂存区"
            if (g_app.shelfVisible) {
                RecomputeShelfRects();
                RECT cur{};
                GetWindowRect(g_app.hwndMain, &cur);
                int w = g_app.dockRect.right - g_app.dockRect.left;
                int h = g_app.dockRect.bottom - g_app.dockRect.top;
                if (cur.left != g_app.dockRect.left || cur.top != g_app.dockRect.top ||
                    cur.right - cur.left != w || cur.bottom - cur.top != h) {
                    if (g_app.animating) {
                        KillTimer(g_app.hwndMain, IDT_ANIM);
                        g_app.animating = false;
                    }
                    SetWindowPos(g_app.hwndMain, nullptr, g_app.dockRect.left, g_app.dockRect.top, w, h,
                                 SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
                    InvalidateRect(g_app.hwndMain, nullptr, FALSE);
                    DebugLog("DragConfirmed relocated shelf to (%ld,%ld,%ld,%ld)",
                             g_app.dockRect.left, g_app.dockRect.top,
                             g_app.dockRect.right, g_app.dockRect.bottom);
                }
                return 0;
            }
            ShowShelf(true);
            return 0;
        }

        case WM_APP_DRAG_ENDED:
            DebugLog("DragEnded shelfVisible=%d items=%zu", g_app.shelfVisible ? 1 : 0, g_app.items.size());
            g_app.dragging = false;
            KillTimer(hwnd, IDT_HIDE_CHECK);
            g_app.emptyHideLeaveStart = 0;
            // IDropTarget::Drop 可能晚于本消息到达，定时器轮询会在条目写入后自动停止
            ScheduleEmptyHideCheck();
            return 0;

        case WM_TIMER:
            if (wp == IDT_DRAG_POLL) {
                PollOleDrag();
                return 0;
            }
            if (wp == IDT_HIDE_CHECK) {
                if (!g_app.shelfVisible || !g_app.items.empty() ||
                    g_app.dragging || g_app.oleDragDetected) {
                    KillTimer(hwnd, IDT_HIDE_CHECK);
                    g_app.emptyHideLeaveStart = 0;
                    return 0;
                }
                short key = GetAsyncKeyState(VK_LBUTTON);
                ULONGLONG waited = GetTickCount64() - g_hideCheckStart;
                // 左键仍按住说明拖放未真正结束，不收起；3 秒兜底防止按键状态异常卡住
                if ((key & 0x8000) && waited < 3000) {
                    g_app.emptyHideLeaveStart = 0;
                    DebugLog("HideCheck defer key=0x%04X waited=%u",
                             static_cast<unsigned short>(key), static_cast<unsigned>(waited));
                    return 0;
                }
                // 鼠标在暂存区内或右键菜单打开时保持显示，并重置离开计时
                if (g_app.contextMenuOpen || CursorInShelf()) {
                    g_app.emptyHideLeaveStart = 0;
                    return 0;
                }
                ULONGLONG now = GetTickCount64();
                if (g_app.emptyHideLeaveStart == 0) {
                    g_app.emptyHideLeaveStart = now;
                } else if (now - g_app.emptyHideLeaveStart >= EMPTY_HIDE_DELAY_MS) {
                    ULONGLONG elapsed = now - g_app.emptyHideLeaveStart;
                    KillTimer(hwnd, IDT_HIDE_CHECK);
                    g_app.emptyHideLeaveStart = 0;
                    DebugLog("HideCheck empty hide after=%u ms items=%zu",
                             static_cast<unsigned>(elapsed), g_app.items.size());
                    HideShelf(true);
                }
                return 0;
            }
            if (wp == IDT_THEME_CHECK) {
                PruneMissingItems();
                if (g_app.settings.theme == ThemeMode::System) {
                    bool dark = IsDarkThemeActive();
                    if (dark != g_app.lastSystemDark) {
                        g_app.lastSystemDark = dark;
                        DebugLog("SystemThemeChanged dark=%d", dark ? 1 : 0);
                        RefreshShelf();
                        if (g_app.hwndSettings)
                            PostMessageW(g_app.hwndSettings, WM_APP_THEME_REFRESH, 0, 0);
                    }
                }
                return 0;
            }
            return 0;

        case WM_APP_REFRESH_SHELF:
            RefreshShelf();
            return 0;

        case WM_APP_SHOW_SETTINGS:
            OpenSettingsWindow();
            return 0;

        case WM_APP_UPDATE_RESULT:
            OnUpdateResult(static_cast<UpdateResult>(wp), lp != 0);
            return 0;

        case WM_APP_WEB_IMAGE_READY:
            OnWebImageResult(reinterpret_cast<WebImageResult*>(lp));
            return 0;

        case WM_APP_TRAY:
            if (LOWORD(lp) == WM_RBUTTONUP || LOWORD(lp) == WM_LBUTTONUP) {
                POINT pt{};
                GetCursorPos(&pt);
                TrayShowMenu(pt);
            }
            return 0;

        case WM_COMMAND: {
            UINT id = LOWORD(wp);
            switch (id) {
                case IDM_TRAY_SHOW: ShowShelf(true); break;
                case IDM_TRAY_HIDE: HideShelf(true); break;
                case IDM_TRAY_SETTINGS: OpenSettingsWindow(); break;
                case IDM_TRAY_EXIT: DestroyWindow(hwnd); break;
            }
            return 0;
        }

        case WM_QUERYENDSESSION:
            return TRUE;

        case WM_ENDSESSION:
            if (wp) DestroyWindow(hwnd);
            return 0;

        case WM_DESTROY:
            StopWebImageLoader();
            StopDragWatcher();
            TrayDestroy();
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static bool CreateHostWindow() {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = HostWndProc;
    wc.hInstance = g_app.hInst;
    wc.lpszClassName = L"YoinkForWindowsHostWindow";
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    g_app.hwndHost = CreateWindowExW(WS_EX_TOOLWINDOW, wc.lpszClassName, L"YoinkForWindowsHost", 0, 0, 0, 0, 0,
                                     nullptr, nullptr, g_app.hInst, nullptr);
    return g_app.hwndHost != nullptr;
}

void OnSettingsChanged() {
    SaveSettings();
    TrayUpdate();
    ApplyRunAtLogin(g_app.settings.runAtLogin);
    RecomputeShelfRects();
    if (g_app.shelfVisible) {
        SetWindowPos(g_app.hwndMain, nullptr, g_app.dockRect.left, g_app.dockRect.top,
                     g_app.dockRect.right - g_app.dockRect.left, g_app.dockRect.bottom - g_app.dockRect.top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
    }
    RefreshShelf();
}

} // namespace fdrag

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int) {
    using namespace fdrag;
    g_app.hInst = hInst;
    g_app.curMonitor.cbSize = sizeof(MONITORINFO);

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    bool preview = false, forceDark = false, showSettings = false;
    if (argv) {
        for (int i = 1; i < argc; ++i) {
            if (_wcsicmp(argv[i], L"--preview") == 0) preview = true;
            if (_wcsicmp(argv[i], L"--dark") == 0) forceDark = true;
            if (_wcsicmp(argv[i], L"--settings") == 0) showSettings = true;
            if (_wcsicmp(argv[i], L"--log") == 0) g_debugLog = true;
        }
        LocalFree(argv);
    }

    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\YoinkForWindows_SingleInstance");
    if (mutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        CloseHandle(mutex);
        return 0;
    }
    g_app.hSingleInstanceMutex = mutex;

    SetProcessDPIAware();
    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_WIN95_CLASSES};
    InitCommonControlsEx(&icc);
    OleInitialize(nullptr);
    Gdiplus::GdiplusStartupInput gsi;
    ULONG_PTR gdiplusToken = 0;
    Gdiplus::GdiplusStartup(&gdiplusToken, &gsi, nullptr);

    MigrateLegacyData();
    LoadSettings();
    ApplyRunAtLogin(g_app.settings.runAtLogin);
    LoadItems();

    if (!CreateHostWindow() || !RegisterShelfWindowClass() || !CreateShelfWindow()) {
        MessageBoxW(nullptr, Tr(StrId::ErrInitWindow), L"Yoink For Windows", MB_ICONERROR);
        return 1;
    }
    PruneMissingItems();
    CleanupPendingPlaceholders();
    TrayInit();
    if (!StartDragWatcher()) {
        MessageBoxW(nullptr, Tr(StrId::ErrDragWatcher), L"Yoink For Windows", MB_ICONWARNING);
    }
    StartThumbnailLoader();
    g_app.lastSystemDark = IsDarkThemeActive();
    SetTimer(g_app.hwndHost, IDT_THEME_CHECK, 1000, nullptr);

    // 仅用于界面核对：--preview 载入示例条目并直接展示暂存区，不写入用户数据文件
    if (preview) {
        if (forceDark) g_app.settings.theme = ThemeMode::Dark;
        ShelfItem a{ShelfItemKind::File, {L"C:\\Windows\\System32\\notepad.exe"}, L"notepad.exe", {}};
        ShelfItem b{ShelfItemKind::File, {L"C:\\Windows\\System32\\mspaint.exe"}, L"mspaint.exe", {}};
        ShelfItem c{ShelfItemKind::File, {L"C:\\Windows\\win.ini"}, L"win.ini", {}};
        g_app.items = {a, b, c};
        ShowShelf(false);
    }
    RequestThumbnailsForAllItems();
    if (showSettings) OpenSettingsWindow();
    StartUpdateCheck(false);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    StopDragWatcher();
    StopThumbnailLoader();
    TrayDestroy();
    ClearIconCache();
    Gdiplus::GdiplusShutdown(gdiplusToken);
    OleUninitialize();
    if (mutex) CloseHandle(mutex);
    return 0;
}
