#include "app.h"
#include "i18n.h"
#include "web_image.h"
#include <gdiplus.h>
#include <algorithm>
#include <cstring>
#include <vector>
#include <utility>

namespace fdrag {

using std::wstring;

constexpr UINT IDC_TAB0 = 3015;
constexpr UINT IDC_TAB1 = 3016;
constexpr UINT IDC_TAB2 = 3017;
constexpr int TITLE_H = 32;
static bool g_titleCloseHover = false;

static HBITMAP g_donateBmp = nullptr;
static int g_donateW = 300, g_donateH = 300;
static HBITMAP LoadDonateBitmap(int& width, int& height);
static bool g_updateChecking = false;
enum class UpdateStatusKind { Prompt, Checking, UpToDate, Available, CheckFailed, ApplyFailed, NoPermission };
static UpdateStatusKind g_updateStatusKind = UpdateStatusKind::Prompt;
static wstring g_updateStatusVersion;
static wstring g_updateStatus;

static ImageCacheStats g_cacheStats;
static wstring g_cacheNotice;

static wstring FormatByteSize(ULONGLONG bytes) {
    wchar_t buf[64];
    if (bytes < 1024) swprintf_s(buf, L"%llu B", bytes);
    else if (bytes < 1024ULL * 1024) swprintf_s(buf, L"%.1f KB", bytes / 1024.0);
    else if (bytes < 1024ULL * 1024 * 1024) swprintf_s(buf, L"%.2f MB", bytes / (1024.0 * 1024.0));
    else swprintf_s(buf, L"%.2f GB", bytes / (1024.0 * 1024.0 * 1024.0));
    return buf;
}

static void RefreshCacheInfo(HWND dlg) {
    g_cacheStats = GetImageCacheStats();
    InvalidateRect(dlg, nullptr, FALSE);
}

static void RebuildUpdateStatus() {
    switch (g_updateStatusKind) {
        case UpdateStatusKind::Prompt:       g_updateStatus = Tr(StrId::StatusPrompt); break;
        case UpdateStatusKind::Checking:     g_updateStatus = Tr(StrId::StatusChecking); break;
        case UpdateStatusKind::UpToDate:     g_updateStatus = Tr(StrId::StatusUpToDate); break;
        case UpdateStatusKind::Available:    g_updateStatus = TrFmt(StrId::StatusAvailableFmt, g_updateStatusVersion); break;
        case UpdateStatusKind::CheckFailed:  g_updateStatus = Tr(StrId::StatusCheckFailed); break;
        case UpdateStatusKind::ApplyFailed:  g_updateStatus = Tr(StrId::StatusApplyFailed); break;
        case UpdateStatusKind::NoPermission: g_updateStatus = Tr(StrId::StatusNoPermission); break;
    }
}

struct SettingsColors {
    COLORREF windowBg, tabText, tabSelected, text, sectionText, hintText, accent, border;
    COLORREF controlBg, controlBorder, controlHover;
};

static bool IsDarkSettings() { return IsDarkThemeActive(); }

static SettingsColors GetSettingsColors() {
    if (IsDarkSettings()) return {RGB(0x2B,0x2B,0x2E), RGB(0xCC,0xCC,0xCC), RGB(255,255,255),
                                  RGB(255,255,255), RGB(0xAA,0xAA,0xAA), RGB(0x77,0x77,0x77), RGB(0x58,0x8B,0xFF),
                                  RGB(72,72,75), RGB(0x3A,0x3A,0x3D), RGB(0x55,0x55,0x59), RGB(0x4A,0x4A,0x4F)};
    return {RGB(255,255,255), RGB(0x55,0x55,0x55), RGB(0,0,0),
            RGB(0x1A,0x1A,0x1A), RGB(0x55,0x55,0x55), RGB(0x88,0x88,0x88), RGB(0x00,0x78,0xD7),
            RGB(163,163,163), RGB(255,255,255), RGB(0xA0,0xA0,0xA0), RGB(0xE8,0xE8,0xE8)};
}

static RECT TitleCloseRect(int w) { return {w - 40, 4, w - 6, TITLE_H - 4}; }

static HFONT MakeFont(int px, int weight = FW_NORMAL) {
    return CreateFontW(-px, 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET,
                       OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                       DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
}

static HFONT g_fontTitle = nullptr, g_fontLabel = nullptr, g_fontHint = nullptr,
             g_fontName = nullptr, g_fontTab = nullptr, g_fontCtrl = nullptr;
static int g_activeTab = 0;
static std::vector<std::pair<HWND, int>> g_tabControls;

static HBRUSH g_bgBrush = nullptr;
static COLORREF g_bgColor = CLR_NONE;
static HBRUSH GetBgBrush(COLORREF color) {
    if (g_bgColor != color) {
        if (g_bgBrush) DeleteObject(g_bgBrush);
        g_bgBrush = CreateSolidBrush(color);
        g_bgColor = color;
    }
    return g_bgBrush;
}

static HWND AddCtrl(HWND parent, const wchar_t* cls, const wchar_t* text, DWORD style,
                    int x, int y, int w, int h, UINT id, int tab) {
    HWND c = CreateWindowExW(0, cls, text, WS_CHILD | (tab < 0 || tab == g_activeTab ? WS_VISIBLE : 0) | style,
                             x, y + TITLE_H, w, h, parent, reinterpret_cast<HMENU>(static_cast<UINT_PTR>(id)),
                             g_app.hInst, nullptr);
    if (c) {
        SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(g_fontCtrl), TRUE);
        g_tabControls.emplace_back(c, tab);
    }
    return c;
}

// ==================== 夜间模式原生控件子类化自绘（Win7+ 兼容，白天完全走系统原生） ====================
static void DrawTextAt(HDC dc, const wchar_t* text, int x, int y, int w, int h,
                       HFONT font, COLORREF color, UINT flags = DT_LEFT | DT_VCENTER | DT_SINGLELINE);

struct SubclassedCtrl { HWND hwnd; WNDPROC orig; int kind; }; // 0=combo 1=slider 2=button
static std::vector<SubclassedCtrl> g_subclassed;

static LRESULT CALLBACK DarkControlSubclassProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    WNDPROC orig = nullptr;
    int kind = -1;
    for (const auto& s : g_subclassed) {
        if (s.hwnd == hwnd) { orig = s.orig; kind = s.kind; break; }
    }
    if (!orig) return CallWindowProcW(orig, hwnd, msg, wp, lp);
    // 滑块两种主题均自绘（去掉系统刻度虚线并统一风格）；其余控件仅夜间自绘
    if (kind != 1 && !IsDarkSettings()) return CallWindowProcW(orig, hwnd, msg, wp, lp);
    if (msg == WM_ERASEBKGND) return TRUE;
    if (msg != WM_PAINT) return CallWindowProcW(orig, hwnd, msg, wp, lp);

    SettingsColors sc = GetSettingsColors();
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    RECT rc{};
    GetClientRect(hwnd, &rc);
    if (kind == 0) {
        FillRect(dc, &rc, GetBgBrush(sc.controlBg));
        FrameRect(dc, &rc, GetBgBrush(sc.controlBorder));
        wchar_t buf[256]{};
        int sel = static_cast<int>(SendMessageW(hwnd, CB_GETCURSEL, 0, 0));
        if (sel >= 0) SendMessageW(hwnd, CB_GETLBTEXT, sel, reinterpret_cast<LPARAM>(buf));
        DrawTextAt(dc, buf, rc.left + 6, rc.top, rc.right - rc.left - 28,
                   rc.bottom - rc.top, g_fontCtrl, sc.text,
                   DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        RECT ar{rc.right - 22, rc.top, rc.right - 4, rc.bottom};
        DrawTextAt(dc, L"\u25BE", ar.left, ar.top, ar.right - ar.left, ar.bottom - ar.top,
                   g_fontCtrl, sc.text, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    } else if (kind == 1) {
        FillRect(dc, &rc, GetBgBrush(sc.windowBg));
        int minV = static_cast<int>(CallWindowProcW(orig, hwnd, TBM_GETRANGEMIN, 0, 0));
        int maxV = static_cast<int>(CallWindowProcW(orig, hwnd, TBM_GETRANGEMAX, 0, 0));
        int pos = static_cast<int>(CallWindowProcW(orig, hwnd, TBM_GETPOS, 0, 0));
        int pad = 10, tl = rc.left + pad, tr = rc.right - pad;
        int cy = (rc.top + rc.bottom) / 2, th = 4;
        float frac = (maxV > minV)
                     ? std::clamp(static_cast<float>(pos - minV) / (maxV - minV), 0.0f, 1.0f) : 0.0f;
        int tx = tl + static_cast<int>((tr - tl) * frac);
        RECT track{tl, cy - th / 2, tr, cy + th / 2};
        FillRect(dc, &track, GetBgBrush(sc.controlBorder));
        if (tx > tl) {
            RECT fill{tl, cy - th / 2, tx, cy + th / 2};
            FillRect(dc, &fill, GetBgBrush(sc.accent));
        }
        Gdiplus::Graphics gr(dc);
        gr.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
        Gdiplus::SolidBrush brush(Gdiplus::Color(255, GetRValue(sc.controlBg),
                                                 GetGValue(sc.controlBg), GetBValue(sc.controlBg)));
        Gdiplus::Pen pen(Gdiplus::Color(255, GetRValue(sc.controlBorder),
                                        GetGValue(sc.controlBorder), GetBValue(sc.controlBorder)), 1.0f);
        gr.FillRectangle(&brush, static_cast<float>(tx - 6), static_cast<float>(cy - 10), 12.0f, 20.0f);
        gr.DrawRectangle(&pen, static_cast<float>(tx - 6), static_cast<float>(cy - 10), 12.0f, 20.0f);
    } else if (kind == 2) {
        FillRect(dc, &rc, GetBgBrush(sc.controlBg));
        FrameRect(dc, &rc, GetBgBrush(sc.controlBorder));
        wchar_t buf[128]{};
        GetWindowTextW(hwnd, buf, 128);
        DrawTextAt(dc, buf, rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top,
                   g_fontCtrl, sc.text, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    }
    EndPaint(hwnd, &ps);
    return 0;
}

static void SubclassDarkControl(HWND hwnd, int kind) {
    if (!hwnd) return;
    WNDPROC orig = reinterpret_cast<WNDPROC>(
        SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(DarkControlSubclassProc)));
    if (orig) g_subclassed.push_back({hwnd, orig, kind});
}

static void RefreshDarkControls() {
    for (const auto& s : g_subclassed)
        RedrawWindow(s.hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW | RDW_ERASE);
}

// 主题切换后强制刷新设置窗口与所有子控件（含自绘 Tab、复选框），消除旧主题底色残留
static void RefreshAllSettingsUI(HWND dlg) {
    for (int i = 0; i < 3; ++i) {
        HWND btn = GetDlgItem(dlg, IDC_TAB0 + i);
        if (btn) RedrawWindow(btn, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_UPDATENOW);
    }
    RefreshDarkControls();
    RedrawWindow(dlg, nullptr, nullptr,
                 RDW_INVALIDATE | RDW_ERASE | RDW_UPDATENOW | RDW_ALLCHILDREN);
}

static void SetComboStrings(HWND dlg, UINT id, const std::vector<const wchar_t*>& items) {
    HWND cb = GetDlgItem(dlg, id);
    if (!cb) return;
    int sel = static_cast<int>(SendMessageW(cb, CB_GETCURSEL, 0, 0));
    SendMessageW(cb, CB_RESETCONTENT, 0, 0);
    for (const wchar_t* t : items)
        SendMessageW(cb, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(t));
    if (sel >= 0 && sel < static_cast<int>(items.size()))
        SendMessageW(cb, CB_SETCURSEL, sel, 0);
}

// 切换语言后即时更新窗口标题、下拉项、复选框、按钮与状态文字
static void RefreshLanguageUI(HWND dlg) {
    SetWindowTextW(dlg, Tr(StrId::SettingsTitle));
    for (int i = 0; i < 3; ++i) {
        HWND btn = GetDlgItem(dlg, IDC_TAB0 + i);
        if (btn) SetWindowTextW(btn, Tr(static_cast<StrId>(static_cast<int>(StrId::TabGeneral) + i)));
    }
    SetComboStrings(dlg, IDC_THEME, {Tr(StrId::ThemeLight), Tr(StrId::ThemeDark), Tr(StrId::ThemeSystem)});
    SetComboStrings(dlg, IDC_LANGUAGE, {Tr(StrId::LanguageChinese), Tr(StrId::LanguageEnglish)});
    SetComboStrings(dlg, IDC_HEIGHT_MODE, {Tr(StrId::HeightMax), Tr(StrId::HeightThree), Tr(StrId::HeightMin)});
    SetComboStrings(dlg, IDC_DOCK_EDGE, {
        Tr(StrId::DockLeftTop), Tr(StrId::DockLeftCenter), Tr(StrId::DockLeftBottom),
        Tr(StrId::DockRightTop), Tr(StrId::DockRightCenter), Tr(StrId::DockRightBottom)});
    struct { UINT id; StrId str; } checks[] = {
        {IDC_RUN_AT_LOGIN, StrId::RunAtLogin},
        {IDC_TRAY_ICON, StrId::ShowTrayIcon},
        {IDC_KEEP_AFTER, StrId::KeepAfterDragOut},
        {IDC_GROUP_FILES, StrId::GroupMultipleFiles},
    };
    for (const auto& c : checks) {
        if (HWND cb = GetDlgItem(dlg, c.id)) SetWindowTextW(cb, Tr(c.str));
    }
    if (HWND btn = GetDlgItem(dlg, IDC_CHECK_UPDATE))
        SetWindowTextW(btn, Tr(g_updateChecking ? StrId::CheckingButton : StrId::CheckUpdate));
    if (HWND btn = GetDlgItem(dlg, IDC_CLEAR_CACHE))
        SetWindowTextW(btn, Tr(StrId::ClearCache));
    RebuildUpdateStatus();
    RefreshCacheInfo(dlg);
    RefreshAllSettingsUI(dlg);
}

static void AddCombo(HWND parent, UINT id, int y, const wchar_t* const* items, int count, int sel, int tab) {
    // Win32 组合框的创建高度决定下拉列表高度；控件本体由系统自动调整为单行
    int dropHeight = 24 + count * 22;
    HWND cb = AddCtrl(parent, L"COMBOBOX", nullptr, CBS_DROPDOWNLIST | WS_VSCROLL | WS_TABSTOP,
                      162, y, 360, dropHeight, id, tab);
    for (int i = 0; i < count; ++i) SendMessageW(cb, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(items[i]));
    SendMessageW(cb, CB_SETCURSEL, sel, 0);
    // Win10+ 让下拉列表滚动条也变深色；动态加载避免新增静态 DLL 依赖，Win7 失败忽略
    if (HMODULE ux = LoadLibraryW(L"uxtheme.dll")) {
        using Fn = HRESULT (WINAPI *)(HWND, LPCWSTR, LPCWSTR);
        if (auto fn = reinterpret_cast<Fn>(GetProcAddress(ux, "SetWindowTheme")))
            fn(cb, L"DarkMode_Explorer", nullptr);
        FreeLibrary(ux);
    }
    SubclassDarkControl(cb, 0);
}

static void AddCheck(HWND parent, UINT id, int y, const wchar_t* text, bool checked, int tab) {
    HWND cb = AddCtrl(parent, L"BUTTON", text, BS_AUTOCHECKBOX | WS_TABSTOP,
                      162, y, 440, 24, id, tab);
    SendMessageW(cb, BM_SETCHECK, checked ? BST_CHECKED : BST_UNCHECKED, 0);
}

static void AddSlider(HWND parent, UINT id, int y, int min, int max, int val, int tab) {
    HWND sl = AddCtrl(parent, L"MSCTLS_TRACKBAR32", nullptr,
                      TBS_HORZ | WS_TABSTOP,
                      162, y, 360, 26, id, tab);
    SendMessageW(sl, TBM_SETRANGE, TRUE, MAKELPARAM(min, max));
    SendMessageW(sl, TBM_SETPOS, TRUE, val);
    SubclassDarkControl(sl, 1);
}

static void DrawTextAt(HDC dc, const wchar_t* text, int x, int y, int w, int h,
                       HFONT font, COLORREF color, UINT flags) {
    HFONT old = static_cast<HFONT>(SelectObject(dc, font));
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, color);
    RECT r{x, y, x + w, y + h};
    DrawTextW(dc, text, -1, &r, flags | DT_NOPREFIX);
    SelectObject(dc, old);
}

static int ComboSel(HWND dlg, UINT id) {
    return static_cast<int>(SendMessageW(GetDlgItem(dlg, id), CB_GETCURSEL, 0, 0));
}
static bool CheckVal(HWND dlg, UINT id) {
    return SendMessageW(GetDlgItem(dlg, id), BM_GETCHECK, 0, 0) == BST_CHECKED;
}
static int SliderVal(HWND dlg, UINT id) {
    return static_cast<int>(SendMessageW(GetDlgItem(dlg, id), TBM_GETPOS, 0, 0));
}

static void ApplyControls(HWND dlg) {
    Settings& s = g_app.settings;
    Language prevLanguage = s.language;
    s.theme = static_cast<ThemeMode>(ComboSel(dlg, IDC_THEME));
    s.language = static_cast<Language>(ComboSel(dlg, IDC_LANGUAGE));
    s.runAtLogin = CheckVal(dlg, IDC_RUN_AT_LOGIN);
    s.showTrayIcon = CheckVal(dlg, IDC_TRAY_ICON);
    s.heightMode = static_cast<ShelfHeightMode>(ComboSel(dlg, IDC_HEIGHT_MODE));
    s.dock = static_cast<DockEdge>(ComboSel(dlg, IDC_DOCK_EDGE));
    s.shelfWidth = SliderVal(dlg, IDC_WIDTH_SLIDER);
    s.screenEdgeMargin = SliderVal(dlg, IDC_MARGIN_SLIDER);
    s.keepItemAfterDragOut = CheckVal(dlg, IDC_KEEP_AFTER);
    s.groupMultipleFiles = CheckVal(dlg, IDC_GROUP_FILES);
    OnSettingsChanged();
    if (prevLanguage != s.language) RefreshLanguageUI(dlg);
    else RefreshAllSettingsUI(dlg);
}

static void SwitchTab(HWND dlg, int tab) {
    g_activeTab = tab;
    if (tab == 1) RefreshCacheInfo(dlg);
    for (auto& kv : g_tabControls)
        ShowWindow(kv.first, (kv.second < 0 || kv.second == tab) ? SW_SHOW : SW_HIDE);
    // 自绘 Tab 按钮需要显式重绘，否则旧选中态下划线残留、新选中项不更新
    for (int i = 0; i < 3; ++i) {
        HWND btn = GetDlgItem(dlg, IDC_TAB0 + i);
        if (btn) RedrawWindow(btn, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
    }
    InvalidateRect(dlg, nullptr, FALSE);
}

static LRESULT CALLBACK SettingsWndProc(HWND dlg, UINT msg, WPARAM wp, LPARAM lp) {
    SettingsColors sc = GetSettingsColors();
    switch (msg) {
        case WM_CREATE: {
            const wchar_t* themes[] = {Tr(StrId::ThemeLight), Tr(StrId::ThemeDark), Tr(StrId::ThemeSystem)};
            const wchar_t* languages[] = {Tr(StrId::LanguageChinese), Tr(StrId::LanguageEnglish)};
            const wchar_t* heightModes[] = {Tr(StrId::HeightMax), Tr(StrId::HeightThree), Tr(StrId::HeightMin)};
            const wchar_t* docks[] = {
                Tr(StrId::DockLeftTop), Tr(StrId::DockLeftCenter), Tr(StrId::DockLeftBottom),
                Tr(StrId::DockRightTop), Tr(StrId::DockRightCenter), Tr(StrId::DockRightBottom)};
            const wchar_t* tabLabels[] = {Tr(StrId::TabGeneral), Tr(StrId::TabShelf), Tr(StrId::TabAbout)};
            for (int i = 0; i < 3; ++i)
                AddCtrl(dlg, L"BUTTON", tabLabels[i], BS_OWNERDRAW | WS_TABSTOP,
                        16, 16 + i * 42, 110, 36, IDC_TAB0 + i, -1);

            AddCombo(dlg, IDC_THEME, 38, themes, 3, static_cast<int>(g_app.settings.theme), 0);
            AddCombo(dlg, IDC_LANGUAGE, 96, languages, 2, static_cast<int>(g_app.settings.language), 0);
            AddCheck(dlg, IDC_RUN_AT_LOGIN, 140, Tr(StrId::RunAtLogin), g_app.settings.runAtLogin, 0);
            AddCheck(dlg, IDC_TRAY_ICON, 170, Tr(StrId::ShowTrayIcon), g_app.settings.showTrayIcon, 0);

            AddCombo(dlg, IDC_HEIGHT_MODE, 40, heightModes, 3, static_cast<int>(g_app.settings.heightMode), 1);
            AddCombo(dlg, IDC_DOCK_EDGE, 94, docks, 6, static_cast<int>(g_app.settings.dock), 1);
            AddSlider(dlg, IDC_WIDTH_SLIDER, 150, 100, 360, g_app.settings.shelfWidth, 1);
            AddSlider(dlg, IDC_MARGIN_SLIDER, 208, 0, 100, g_app.settings.screenEdgeMargin, 1);
            AddCheck(dlg, IDC_KEEP_AFTER, 248, Tr(StrId::KeepAfterDragOut),
                     g_app.settings.keepItemAfterDragOut, 1);
            AddCheck(dlg, IDC_GROUP_FILES, 278, Tr(StrId::GroupMultipleFiles), g_app.settings.groupMultipleFiles, 1);

            HWND clearCache = AddCtrl(dlg, L"BUTTON", Tr(StrId::ClearCache), BS_PUSHBUTTON | WS_TABSTOP,
                                      162, 372, 150, 28, IDC_CLEAR_CACHE, 1);
            SubclassDarkControl(clearCache, 2);
            RefreshCacheInfo(dlg);

            HWND upd = AddCtrl(dlg, L"BUTTON", Tr(StrId::CheckUpdate), BS_PUSHBUTTON | WS_TABSTOP,
                               310, 198, 180, 28, IDC_CHECK_UPDATE, 2);
            SubclassDarkControl(upd, 2);
            RebuildUpdateStatus();
            SwitchTab(dlg, 0);
            return 0;
        }
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(dlg, &ps);
            RECT rc{};
            GetClientRect(dlg, &rc);
            HBRUSH bg = GetBgBrush(sc.windowBg);
            FillRect(dc, &rc, bg);

            // 自绘标题栏（Win7 起夜间模式同样为深色，无需 DWM 支持）
            RECT sep{0, TITLE_H - 1, rc.right, TITLE_H};
            HBRUSH sepBrush = CreateSolidBrush(sc.border);
            FillRect(dc, &sep, sepBrush);
            DeleteObject(sepBrush);
            DrawTextAt(dc, Tr(StrId::SettingsTitle), 12, 0, 200, TITLE_H, g_fontTab, sc.text);
            RECT cr = TitleCloseRect(rc.right);
            if (g_titleCloseHover) {
                HBRUSH hb = CreateSolidBrush(RGB(232, 17, 35));
                FillRect(dc, &cr, hb);
                DeleteObject(hb);
            }
            DrawTextAt(dc, L"\u2715", cr.left, cr.top, cr.right - cr.left, cr.bottom - cr.top,
                       g_fontLabel, g_titleCloseHover ? RGB(255, 255, 255) : sc.text,
                       DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            HPEN framePen = CreatePen(PS_SOLID, 1, sc.border);
            HGDIOBJ opFrame = SelectObject(dc, framePen);
            HGDIOBJ obFrame = SelectObject(dc, GetStockObject(NULL_BRUSH));
            Rectangle(dc, 0, 0, rc.right, rc.bottom);
            SelectObject(dc, obFrame);
            SelectObject(dc, opFrame);
            DeleteObject(framePen);

            POINT org{};
            OffsetViewportOrgEx(dc, 0, TITLE_H, &org);

            // Tab 栏与内容区之间的竖向分隔线（自标题栏下沿贯通到底部）
            RECT vsep{140, 0, 141, rc.bottom - TITLE_H};
            FillRect(dc, &vsep, GetBgBrush(sc.border));

            if (g_activeTab == 0) {
                DrawTextAt(dc, Tr(StrId::SectionAppearance), 162, 18, 300, 20, g_fontLabel, sc.sectionText);
                DrawTextAt(dc, Tr(StrId::LabelLanguage), 162, 76, 300, 20, g_fontLabel, sc.sectionText);
            } else if (g_activeTab == 1) {
                DrawTextAt(dc, Tr(StrId::SectionShelfHeight), 162, 22, 300, 18, g_fontLabel, sc.sectionText);
                DrawTextAt(dc, Tr(StrId::SectionPosition), 162, 76, 300, 18, g_fontLabel, sc.sectionText);
                DrawTextAt(dc, Tr(StrId::SectionShelfWidth), 162, 130, 260, 20, g_fontLabel, sc.sectionText);
                wchar_t buf[32];
                swprintf_s(buf, L"%d px", SliderVal(dlg, IDC_WIDTH_SLIDER));
                DrawTextAt(dc, buf, 450, 130, 72, 20, g_fontLabel, sc.text, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
                DrawTextAt(dc, Tr(StrId::SectionEdgeMargin), 162, 188, 300, 20, g_fontLabel, sc.sectionText);
                swprintf_s(buf, L"%d px", SliderVal(dlg, IDC_MARGIN_SLIDER));
                DrawTextAt(dc, buf, 450, 188, 72, 20, g_fontLabel, sc.text, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
                DrawTextAt(dc, Tr(StrId::SectionCache), 162, 316, 300, 20, g_fontLabel, sc.sectionText);
                wstring sizeText = TrFmt(StrId::CacheSizeFmt, FormatByteSize(g_cacheStats.totalBytes));
                DrawTextAt(dc, sizeText.c_str(), 162, 342, 440, 20, g_fontLabel, sc.text);
                wstring hintText = !g_cacheNotice.empty()
                    ? g_cacheNotice
                    : TrFmt(StrId::CacheCleanableFmt, FormatByteSize(g_cacheStats.cleanableBytes));
                DrawTextAt(dc, hintText.c_str(), 162, 408, 460, 20, g_fontHint, sc.hintText);
            } else {
                // 关于页内容以右侧内容区（x=141..660，中心 400）水平居中
                HICON appIcon = reinterpret_cast<HICON>(LoadImageW(g_app.hInst, MAKEINTRESOURCE(IDI_APP),
                                                                  IMAGE_ICON, 96, 96, LR_DEFAULTCOLOR));
                if (appIcon) {
                    DrawIconEx(dc, 352, 26, appIcon, 96, 96, 0, nullptr, DI_NORMAL);
                    DestroyIcon(appIcon);
                }
                DrawTextAt(dc, L"Yoink For Windows", 220, 136, 360, 26, g_fontName, sc.text,
                           DT_CENTER | DT_VCENTER | DT_SINGLELINE);
                wstring verText = TrFmt(StrId::VersionFmt, APP_VERSION_W);
                DrawTextAt(dc, verText.c_str(), 220, 164, 360, 20, g_fontLabel, sc.sectionText,
                           DT_CENTER | DT_VCENTER | DT_SINGLELINE);
                DrawTextAt(dc, g_updateStatus.c_str(), 220, 230, 360, 18, g_fontHint,
                           g_updateChecking ? sc.sectionText : sc.hintText,
                           DT_CENTER | DT_VCENTER | DT_SINGLELINE);
                DrawTextAt(dc, Tr(StrId::SupportDeveloper), 316, 252, 168, 22, g_fontLabel, sc.text, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
                if (g_donateBmp) {
                    HDC mem = CreateCompatibleDC(dc);
                    HGDIOBJ old = SelectObject(mem, g_donateBmp);
                    StretchBlt(dc, 320, 282, 160, 160, mem, 0, 0, g_donateW, g_donateH, SRCCOPY);
                    SelectObject(mem, old);
                    DeleteDC(mem);
                }
            }
            SetViewportOrgEx(dc, org.x, org.y, nullptr);
            EndPaint(dlg, &ps);
            return 0;
        }
        case WM_MOUSEMOVE: {
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            RECT rc{};
            GetClientRect(dlg, &rc);
            bool hover = (pt.y < TITLE_H && PtInRect(&TitleCloseRect(rc.right), pt) != FALSE);
            if (hover != g_titleCloseHover) {
                g_titleCloseHover = hover;
                InvalidateRect(dlg, nullptr, FALSE);
            }
            return 0;
        }
        case WM_LBUTTONDOWN: {
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            if (pt.y >= TITLE_H) return DefWindowProcW(dlg, msg, wp, lp);
            RECT rc{};
            GetClientRect(dlg, &rc);
            if (PtInRect(&TitleCloseRect(rc.right), pt)) {
                DestroyWindow(dlg);
                return 0;
            }
            ReleaseCapture();
            SendMessageW(dlg, WM_NCLBUTTONDOWN, HTCAPTION, 0);
            return 0;
        }
        case WM_LBUTTONUP:
            if (g_titleCloseHover) {
                g_titleCloseHover = false;
                InvalidateRect(dlg, nullptr, FALSE);
            }
            return 0;
        case WM_CTLCOLORSTATIC:
            SetBkMode(reinterpret_cast<HDC>(wp), TRANSPARENT);
            SetTextColor(reinterpret_cast<HDC>(wp), sc.text);
            return reinterpret_cast<LRESULT>(GetBgBrush(sc.windowBg));
        case WM_CTLCOLORLISTBOX:
            SetBkMode(reinterpret_cast<HDC>(wp), TRANSPARENT);
            SetTextColor(reinterpret_cast<HDC>(wp), sc.text);
            return reinterpret_cast<LRESULT>(GetBgBrush(sc.controlBg));
        case WM_DRAWITEM: {
            auto* dis = reinterpret_cast<DRAWITEMSTRUCT*>(lp);
            int idx = static_cast<int>(dis->CtlID - IDC_TAB0);
            if (idx < 0 || idx > 2) return FALSE;
            FillRect(dis->hDC, &dis->rcItem, GetBgBrush(sc.windowBg));
            const wchar_t* labels[] = {Tr(StrId::TabGeneral), Tr(StrId::TabShelf), Tr(StrId::TabAbout)};
            DrawTextAt(dis->hDC, labels[idx], dis->rcItem.left + 10, dis->rcItem.top,
                       dis->rcItem.right - dis->rcItem.left - 10,
                       dis->rcItem.bottom - dis->rcItem.top - 2,
                       g_fontTab, idx == g_activeTab ? sc.tabSelected : sc.tabText);
            if (idx == g_activeTab) {
                RECT line{dis->rcItem.left, dis->rcItem.bottom - 2, dis->rcItem.right, dis->rcItem.bottom};
                HBRUSH accent = CreateSolidBrush(sc.accent);
                FillRect(dis->hDC, &line, accent);
                DeleteObject(accent);
            }
            return TRUE;
        }
        case WM_APP_THEME_REFRESH:
            RefreshAllSettingsUI(dlg);
            return 0;
        case WM_APP_CACHE_REFRESH:
            RefreshCacheInfo(dlg);
            return 0;
        case WM_ACTIVATE:
            if (LOWORD(wp) != WA_INACTIVE) RefreshCacheInfo(dlg);
            break;
        case WM_APP_UPDATE_RESULT: {
            g_updateChecking = false;
            HWND btn = GetDlgItem(dlg, IDC_CHECK_UPDATE);
            if (btn) {
                SetWindowTextW(btn, Tr(StrId::CheckUpdate));
                EnableWindow(btn, TRUE);
            }
            switch (static_cast<UpdateResult>(wp)) {
                case UpdateResult::UpToDate: g_updateStatusKind = UpdateStatusKind::UpToDate; break;
                case UpdateResult::Available:
                    g_updateStatusKind = UpdateStatusKind::Available;
                    g_updateStatusVersion = g_updateInfo.version;
                    break;
                case UpdateResult::CheckFailed: g_updateStatusKind = UpdateStatusKind::CheckFailed; break;
                case UpdateResult::ApplyFailed: g_updateStatusKind = UpdateStatusKind::ApplyFailed; break;
                case UpdateResult::NoPermission: g_updateStatusKind = UpdateStatusKind::NoPermission; break;
            }
            RebuildUpdateStatus();
            InvalidateRect(dlg, nullptr, FALSE);
            return 0;
        }
        case WM_HSCROLL: {
            HWND sl = reinterpret_cast<HWND>(lp);
            if (sl == GetDlgItem(dlg, IDC_WIDTH_SLIDER) || sl == GetDlgItem(dlg, IDC_MARGIN_SLIDER))
                ApplyControls(dlg);
            return 0;
        }
        case WM_COMMAND: {
            UINT id = LOWORD(wp);
            UINT code = HIWORD(wp);
            if (id >= IDC_TAB0 && id <= IDC_TAB2) { SwitchTab(dlg, id - IDC_TAB0); return 0; }
            if (id == IDC_CLEAR_CACHE) {
                ULONGLONG before = g_cacheStats.totalBytes;
                int deleted = ClearImageCache();
                RefreshCacheInfo(dlg);
                ULONGLONG freed = before >= g_cacheStats.totalBytes ? before - g_cacheStats.totalBytes : 0;
                g_cacheNotice = deleted > 0
                    ? TrFmt(StrId::CacheClearedFmt, FormatByteSize(freed))
                    : Tr(StrId::CacheNothingToClean);
                InvalidateRect(dlg, nullptr, FALSE);
                return 0;
            }
            if (id == IDC_CHECK_UPDATE) {
                if (g_updateChecking) return 0;
                g_updateChecking = true;
                g_updateStatusKind = UpdateStatusKind::Checking;
                RebuildUpdateStatus();
                HWND btn = GetDlgItem(dlg, IDC_CHECK_UPDATE);
                if (btn) {
                    SetWindowTextW(btn, Tr(StrId::CheckingButton));
                    EnableWindow(btn, FALSE);
                }
                InvalidateRect(dlg, nullptr, FALSE);
                StartUpdateCheck(true);
                return 0;
            }
            if (code == CBN_SELCHANGE || code == BN_CLICKED) ApplyControls(dlg);
            return 0;
        }
        case WM_CLOSE:
            DestroyWindow(dlg);
            return 0;
        case WM_DESTROY:
            g_app.hwndSettings = nullptr;
            g_updateChecking = false;
            g_tabControls.clear();
            return 0;
    }
    return DefWindowProcW(dlg, msg, wp, lp);
}

void OpenSettingsWindow() {
    if (g_app.hwndSettings && IsWindow(g_app.hwndSettings)) {
        ShowWindow(g_app.hwndSettings, SW_RESTORE);
        SetForegroundWindow(g_app.hwndSettings);
        return;
    }
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = SettingsWndProc;
    wc.hInstance = g_app.hInst;
    wc.hbrBackground = reinterpret_cast<HBRUSH>(COLOR_BTNFACE + 1);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"YoinkForWindowsSettingsWindow";
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return;

    if (!g_fontTitle) {
        g_fontTitle = MakeFont(24, FW_SEMIBOLD);
        g_fontLabel = MakeFont(16);
        g_fontHint = MakeFont(15);
        g_fontName = MakeFont(21);
        g_fontTab = MakeFont(17);
        g_fontCtrl = MakeFont(16);
    }
    g_activeTab = 0;
    g_tabControls.clear();
    if (!g_donateBmp) g_donateBmp = LoadDonateBitmap(g_donateW, g_donateH);
    g_app.hwndSettings = CreateWindowExW(WS_EX_CONTROLPARENT, wc.lpszClassName, Tr(StrId::SettingsTitle),
                                         WS_POPUP | WS_SYSMENU | WS_CLIPCHILDREN,
                                         0, 0, 660, 620, g_app.hwndHost, nullptr, g_app.hInst, nullptr);
    if (!g_app.hwndSettings) return;
    RECT r{};
    GetWindowRect(g_app.hwndSettings, &r);
    SetWindowPos(g_app.hwndSettings, HWND_TOP,
                 (GetSystemMetrics(SM_CXSCREEN) - (r.right - r.left)) / 2,
                 (GetSystemMetrics(SM_CYSCREEN) - (r.bottom - r.top)) / 2,
                 0, 0, SWP_NOSIZE);
    ShowWindow(g_app.hwndSettings, SW_SHOW);
    UpdateWindow(g_app.hwndSettings);
}

// ==================== 援助开发者图片窗口 ====================

static HBITMAP LoadDonateBitmap(int& width, int& height) {
    HRSRC res = FindResourceW(g_app.hInst, MAKEINTRESOURCE(IDR_DONATE), L"PNG");
    if (!res) return nullptr;
    HGLOBAL hg = LoadResource(g_app.hInst, res);
    void* data = LockResource(hg);
    DWORD size = SizeofResource(g_app.hInst, res);
    if (!data || !size) return nullptr;

    ULONG_PTR token = 0;
    Gdiplus::GdiplusStartupInput input;
    if (Gdiplus::GdiplusStartup(&token, &input, nullptr) != Gdiplus::Ok) return nullptr;

    HBITMAP hbmp = nullptr;
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, size);
    if (mem) {
        void* dst = GlobalLock(mem);
        memcpy(dst, data, size);
        GlobalUnlock(mem);
        IStream* stream = nullptr;
        if (SUCCEEDED(CreateStreamOnHGlobal(mem, TRUE, &stream))) {
            Gdiplus::Bitmap* bmp = Gdiplus::Bitmap::FromStream(stream);
            if (bmp) {
                width = static_cast<int>(bmp->GetWidth());
                height = static_cast<int>(bmp->GetHeight());
                bmp->GetHBITMAP(Gdiplus::Color(255, 255, 255, 255), &hbmp);
                delete bmp;
            }
            stream->Release();
        }
    }
    Gdiplus::GdiplusShutdown(token);
    return hbmp;
}

static LRESULT CALLBACK DonateWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rc{};
        GetClientRect(hwnd, &rc);
        FillRect(dc, &rc, reinterpret_cast<HBRUSH>(GetStockObject(WHITE_BRUSH)));
        if (g_donateBmp) {
            HDC mem = CreateCompatibleDC(dc);
            HGDIOBJ old = SelectObject(mem, g_donateBmp);
            BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
            SelectObject(mem, old);
            DeleteDC(mem);
        }
        EndPaint(hwnd, &ps);
        return 0;
    }
    if (msg == WM_CLOSE || msg == WM_DESTROY) {
        DestroyWindow(hwnd);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void ShowDonateWindow() {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = DonateWndProc;
    wc.hInstance = g_app.hInst;
    wc.lpszClassName = L"YoinkForWindowsDonateWindow";
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return;
    if (!g_donateBmp) g_donateBmp = LoadDonateBitmap(g_donateW, g_donateH);
    int w = std::clamp(g_donateW, 200, 420);
    int h = std::clamp(g_donateH, 200, 520);
    HWND hwnd = CreateWindowExW(WS_EX_DLGMODALFRAME, wc.lpszClassName, Tr(StrId::SupportDeveloper),
                                WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU,
                                0, 0, w, h, g_app.hwndSettings, nullptr, g_app.hInst, nullptr);
    if (!hwnd) return;
    RECT r{};
    GetWindowRect(hwnd, &r);
    HWND owner = g_app.hwndSettings ? g_app.hwndSettings : g_app.hwndMain;
    RECT orc{};
    GetWindowRect(owner, &orc);
    SetWindowPos(hwnd, HWND_TOP, orc.left + (orc.right - orc.left - (r.right - r.left)) / 2,
                 orc.top + (orc.bottom - orc.top - (r.bottom - r.top)) / 2,
                 0, 0, SWP_NOSIZE);
    ShowWindow(hwnd, SW_SHOW);
}

} // namespace fdrag
