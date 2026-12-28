#include "app.h"
#include "i18n.h"
#include "web_image.h"
#include "../resource.h"
#include <gdiplus.h>
#include <algorithm>
#include <set>
#include <cstring>
#include <cmath>

namespace fdrag {

using std::wstring;
using std::vector;

// 与原版 MainWindow.axaml 一致的几何尺寸（Yoink 式窄条大图标卡片）
constexpr int HEADER_H = 32;
constexpr int DIVIDER_H = 1;
constexpr int CARD_PAD = 6;
constexpr int CARD_GAP = 8;
constexpr int CARD_PAD_X = 4;
constexpr int CARD_PAD_Y = 8;
constexpr int ICON_SIZE = 64;
constexpr int CARD_TEXT_H = 18;
constexpr int CARD_H = CARD_PAD_Y + ICON_SIZE + 2 + CARD_TEXT_H + CARD_PAD_Y; // 100
constexpr int CLOSE_BTN = 20;
constexpr int WHEEL_SCROLL_PX = 100; // 每格滚轮(120 delta)滚动约一张卡片高
constexpr int CORNER_D = 24;   // 圆角半径 12px（RoundRect 参数为直径）
constexpr int CARD_CORNER_D = 20;

static HWND g_inlineEdit;              // 卡片文字行内重命名编辑框
static int g_inlineEditIndex;
static bool g_animHide = false;
static int g_dragItem = -1;
static const GUID kIID_IDataObject = {
    0x0000010e, 0x0000, 0x0000, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};

// ==================== 暂存窗 IDropTarget ====================

constexpr size_t MAX_DRAG_TEXT_LEN = 65536; // 超过 64K 字符不接收，避免阻塞 UI 线程

static DWORD EffectFromKeys(DWORD keys) {
    if (keys & MK_SHIFT) return DROPEFFECT_MOVE;
    return DROPEFFECT_COPY;
}

static bool DataObjectHasFormat(IDataObject* obj, CLIPFORMAT cf) {
    if (!obj) return false;
    FORMATETC fe{cf, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    return obj->QueryGetData(&fe) == S_OK;
}

// 读取 IDataObject 中的纯文本：优先 CF_UNICODETEXT，其次 CF_TEXT(ANSI)；过滤控制字符与 NUL
static bool ReadDragText(IDataObject* obj, CLIPFORMAT cf, wstring& out) {
    if (!obj) return false;
    FORMATETC fe{cf, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    STGMEDIUM stg{};
    if (FAILED(obj->GetData(&fe, &stg)) || !stg.hGlobal) {
        if (stg.pUnkForRelease) ReleaseStgMedium(&stg);
        return false;
    }
    SIZE_T bytes = GlobalSize(stg.hGlobal);
    void* raw = GlobalLock(stg.hGlobal);
    if (!raw) {
        ReleaseStgMedium(&stg);
        return false;
    }
    wstring wide;
    if (cf == CF_UNICODETEXT) {
        const wchar_t* p = static_cast<const wchar_t*>(raw);
        SIZE_T maxChars = std::min<SIZE_T>(bytes / sizeof(wchar_t), MAX_DRAG_TEXT_LEN);
        for (SIZE_T i = 0; i < maxChars && p[i] != L'\0'; ++i) wide.push_back(p[i]);
    } else {
        int len = MultiByteToWideChar(CP_ACP, 0, static_cast<const char*>(raw),
                                      static_cast<int>(std::min<SIZE_T>(bytes, MAX_DRAG_TEXT_LEN * 2)),
                                      nullptr, 0);
        if (len > 0) {
            wide.resize(static_cast<size_t>(len));
            MultiByteToWideChar(CP_ACP, 0, static_cast<const char*>(raw),
                                static_cast<int>(std::min<SIZE_T>(bytes, MAX_DRAG_TEXT_LEN * 2)),
                                &wide[0], len);
        }
    }
    GlobalUnlock(stg.hGlobal);
    ReleaseStgMedium(&stg);

    wstring clean;
    clean.reserve(wide.size());
    for (wchar_t ch : wide) {
        if (ch == L'\0') break;
        if (ch == L'\t' || ch == L'\r' || ch == L'\n' || ch >= 0x20) clean.push_back(ch);
        if (clean.size() >= MAX_DRAG_TEXT_LEN) break;
    }
    out = std::move(clean);
    return !out.empty();
}

class ShelfDropTarget : public IDropTarget {
public:
    LONG refs = 1;
    DWORD acceptEffect = DROPEFFECT_NONE;

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IDropTarget)) {
            *ppv = static_cast<IDropTarget*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&refs)); }
    ULONG STDMETHODCALLTYPE Release() override { return static_cast<ULONG>(InterlockedDecrement(&refs)); }
    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* obj, DWORD keys, POINTL, DWORD* effect) override {
        bool hasFiles = DataObjectHasFormat(obj, CF_HDROP);
        bool hasText = DataObjectHasFormat(obj, CF_UNICODETEXT) || DataObjectHasFormat(obj, CF_TEXT);
        bool hasWebImage = HasWebImageFormat(obj);
        // 网页图片只能复制，不产生移动语义；本地文件与文本保持原有 Shift 行为
        acceptEffect = (hasFiles || hasText || hasWebImage)
                     ? (hasWebImage ? DROPEFFECT_COPY : EffectFromKeys(keys))
                     : DROPEFFECT_NONE;
        *effect = acceptEffect;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragOver(DWORD, POINTL, DWORD* effect) override {
        *effect = acceptEffect;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragLeave() override {
        acceptEffect = DROPEFFECT_NONE;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Drop(IDataObject* obj, DWORD keys, POINTL, DWORD* effect) override {
        vector<wstring> paths;
        FORMATETC fe{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        STGMEDIUM stg{};
        if (obj && SUCCEEDED(obj->GetData(&fe, &stg)) && stg.hGlobal) {
            HDROP hd = static_cast<HDROP>(GlobalLock(stg.hGlobal));
            if (hd) {
                UINT count = DragQueryFileW(hd, 0xFFFFFFFF, nullptr, 0);
                for (UINT i = 0; i < count; ++i) {
                    wchar_t buf[MAX_PATH * 4];
                    if (DragQueryFileW(hd, i, buf, MAX_PATH * 4) > 0) paths.emplace_back(buf);
                }
                GlobalUnlock(stg.hGlobal);
            }
            ReleaseStgMedium(&stg);
        }
        if (!paths.empty()) {
            ShelfAddPaths(paths);
            *effect = EffectFromKeys(keys);
            return S_OK;
        }
        // 网页图片：URL 异步下载 / 位图编码，落盘后复用文件条目流程
        if (HandleWebImageDrop(obj)) {
            *effect = DROPEFFECT_COPY;
            return S_OK;
        }
        wstring text;
        if (ReadDragText(obj, CF_UNICODETEXT, text) || ReadDragText(obj, CF_TEXT, text)) {
            ShelfAddText(text);
            *effect = DROPEFFECT_COPY; // 文本拖入始终是复制，不产生移动语义
            return S_OK;
        }
        *effect = DROPEFFECT_NONE;
        return S_OK;
    }
};
static ShelfDropTarget g_shelfTarget;

// ==================== 纯文本拖出 IDataObject ====================

class ShelfFormatEnum : public IEnumFORMATETC {
public:
    LONG refs = 1;
    ULONG pos = 0;
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IEnumFORMATETC)) {
            *ppv = static_cast<IEnumFORMATETC*>(this); AddRef(); return S_OK;
        }
        *ppv = nullptr; return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&refs)); }
    ULONG STDMETHODCALLTYPE Release() override { return static_cast<ULONG>(InterlockedDecrement(&refs)); }
    HRESULT STDMETHODCALLTYPE Next(ULONG celt, FORMATETC* rgelt, ULONG* pceltFetched) override {
        if (!rgelt) return E_INVALIDARG;
        ULONG done = 0;
        if (pos == 0 && celt > 0) {
            rgelt[0] = {CF_UNICODETEXT, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
            pos = 1; done = 1;
        }
        if (pceltFetched) *pceltFetched = done;
        return done == celt ? S_OK : S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE Skip(ULONG celt) override {
        pos = std::min<ULONG>(1, pos + celt);
        return pos >= 1 ? S_OK : S_FALSE;
    }
    HRESULT STDMETHODCALLTYPE Reset() override { pos = 0; return S_OK; }
    HRESULT STDMETHODCALLTYPE Clone(IEnumFORMATETC** ppenum) override {
        if (!ppenum) return E_INVALIDARG;
        auto* e = new ShelfFormatEnum();
        e->pos = pos;
        *ppenum = e;
        return S_OK;
    }
};

class ShelfTextDataObject : public IDataObject {
public:
    LONG refs = 1;
    wstring text;
    explicit ShelfTextDataObject(const wstring& t) : text(t) {}

    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (IsEqualIID(riid, IID_IUnknown) || IsEqualIID(riid, IID_IDataObject)) {
            *ppv = static_cast<IDataObject*>(this); AddRef(); return S_OK;
        }
        *ppv = nullptr; return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return static_cast<ULONG>(InterlockedIncrement(&refs)); }
    ULONG STDMETHODCALLTYPE Release() override { return static_cast<ULONG>(InterlockedDecrement(&refs)); }
    HRESULT STDMETHODCALLTYPE GetData(FORMATETC* pfe, STGMEDIUM* pstm) override {
        if (!pfe || !pstm) return E_INVALIDARG;
        if (pfe->cfFormat != CF_UNICODETEXT || pfe->dwAspect != DVASPECT_CONTENT ||
            !(pfe->tymed & TYMED_HGLOBAL)) return DV_E_FORMATETC;
        SIZE_T bytes = (text.size() + 1) * sizeof(wchar_t);
        HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
        if (!mem) return STG_E_MEDIUMFULL;
        if (wchar_t* dst = static_cast<wchar_t*>(GlobalLock(mem))) {
            memcpy(dst, text.c_str(), bytes);
            GlobalUnlock(mem);
        } else {
            GlobalFree(mem);
            return E_OUTOFMEMORY;
        }
        ZeroMemory(pstm, sizeof(*pstm));
        pstm->hGlobal = mem;
        pstm->tymed = TYMED_HGLOBAL;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetDataHere(FORMATETC*, STGMEDIUM*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE QueryGetData(FORMATETC* pfe) override {
        if (!pfe) return E_INVALIDARG;
        if (pfe->cfFormat == CF_UNICODETEXT &&
            (pfe->dwAspect == DVASPECT_CONTENT || pfe->dwAspect == static_cast<DWORD>(-1)) &&
            (pfe->tymed & TYMED_HGLOBAL)) return S_OK;
        return DV_E_FORMATETC;
    }
    HRESULT STDMETHODCALLTYPE GetCanonicalFormatEtc(FORMATETC* pfeIn, FORMATETC* pfeOut) override {
        if (!pfeOut) return E_INVALIDARG;
        *pfeOut = *pfeIn;
        pfeOut->ptd = nullptr;
        return DATA_S_SAMEFORMATETC;
    }
    HRESULT STDMETHODCALLTYPE SetData(FORMATETC*, STGMEDIUM*, BOOL) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE EnumFormatEtc(DWORD dir, IEnumFORMATETC** ppenum) override {
        if (!ppenum) return E_INVALIDARG;
        if (dir != DATADIR_GET) { *ppenum = nullptr; return E_NOTIMPL; }
        *ppenum = new ShelfFormatEnum();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DAdvise(FORMATETC*, DWORD, IAdviseSink*, DWORD*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE DUnadvise(DWORD) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE EnumDAdvise(IEnumSTATDATA**) override { return E_NOTIMPL; }
};

// ==================== 几何与命中测试 ====================

static int ContentHeight() {
    return CARD_PAD * 2 + static_cast<int>(g_app.items.size()) * (CARD_H + CARD_GAP);
}

static int VisibleContentHeight() {
    int h = g_app.dockRect.bottom - g_app.dockRect.top;
    return std::max(0, h - HEADER_H - DIVIDER_H);
}

static int MaxScrollY() {
    return std::max(0, ContentHeight() - VisibleContentHeight());
}

static void ClampScrollY() {
    g_app.scrollY = std::clamp(g_app.scrollY, 0, MaxScrollY());
}

static int ShelfHeightForMode(int workH, int margin) {
    int minH = HEADER_H + DIVIDER_H + CARD_PAD * 2 + CARD_H;
    int availH = std::max(minH, workH - 2 * margin);
    switch (g_app.settings.heightMode) {
        case ShelfHeightMode::Max: return availH;
        case ShelfHeightMode::Min: return minH;
        case ShelfHeightMode::Three:
        default:
            // 3 张完整卡片 + 第 4 张露半张（42px）+ 上下内边距
            return std::min(availH, HEADER_H + DIVIDER_H + CARD_PAD * 2 +
                                    3 * (CARD_H + CARD_GAP) + CARD_H / 2);
    }
}

static void ApplyRoundRegion(HWND hwnd, int w, int h) {
    HRGN rgn = CreateRoundRectRgn(0, 0, w + 1, h + 1, CORNER_D, CORNER_D);
    SetWindowRgn(hwnd, rgn, TRUE);
}

void RecomputeShelfRects() {
    POINT cur{};
    GetCursorPos(&cur);
    HMONITOR mon = MonitorFromPoint(cur, MONITOR_DEFAULTTONEAREST);
    g_app.curMonitor.cbSize = sizeof(MONITORINFO);
    GetMonitorInfoW(mon, &g_app.curMonitor);
    RECT work = g_app.curMonitor.rcWork;
    int w = g_app.settings.shelfWidth;
    int margin = g_app.settings.screenEdgeMargin;
    int workH = work.bottom - work.top;
    int h = ShelfHeightForMode(workH, margin);
    bool left = static_cast<int>(g_app.settings.dock) <= 2;
    int anchor = static_cast<int>(g_app.settings.dock) % 3;
    int x = left ? work.left + margin : work.right - margin - w;
    int y = anchor == 0 ? work.top + margin
          : anchor == 2 ? work.bottom - margin - h
                        : work.top + (workH - h) / 2;
    g_app.dockRect = {x, y, x + w, y + h};
    g_app.hiddenRect = left ? RECT{work.left - w - 8, y, work.left - 8, y + h}
                            : RECT{work.right + 8, y, work.right + w + 8, y + h};
    ClampScrollY();
}

static int CardTop(int i) {
    return HEADER_H + DIVIDER_H + CARD_PAD + i * (CARD_H + CARD_GAP) - g_app.scrollY;
}
static RECT CardRect(int i, int w) { return {CARD_PAD, CardTop(i), w - CARD_PAD, CardTop(i) + CARD_H}; }
static RECT CloseRect(int i, int w) {
    RECT c = CardRect(i, w);
    return {c.right - CLOSE_BTN, c.top - 4, c.right, c.top - 4 + CLOSE_BTN};
}
static RECT SettingsRect(int w) { (void)w; return {6, 4, 36, HEADER_H - 4}; }
static RECT ClearRect(int w) { return {w - 36, 4, w - 6, HEADER_H - 4}; }

// 返回：0=无，1=设置按钮，2=清空按钮，3=条目，4=条目关闭按钮；index 输出条目索引
static int HitTest(POINT pt, int& index) {
    index = -1;
    int w = g_app.settings.shelfWidth;
    if (pt.y >= 0 && pt.y < HEADER_H) {
        if (PtInRect(&SettingsRect(w), pt)) return 1;
        if (PtInRect(&ClearRect(w), pt)) return 2;
        return 0;
    }
    if (pt.y <= HEADER_H + DIVIDER_H) return 0;
    int n = static_cast<int>(g_app.items.size());
    for (int i = 0; i < n; ++i) {
        RECT cr = CloseRect(i, w);
        if (PtInRect(&cr, pt)) { index = i; return 4; }
    }
    int rel = pt.y + g_app.scrollY - (HEADER_H + DIVIDER_H + CARD_PAD);
    if (rel < 0) return 0;
    int i = rel / (CARD_H + CARD_GAP);
    if (i < 0 || i >= n) return 0;
    if (rel - i * (CARD_H + CARD_GAP) > CARD_H) return 0;
    RECT card = CardRect(i, w);
    if (pt.x < card.left || pt.x > card.right) return 0;
    index = i;
    return 3;
}

// ==================== 绘制 ====================

static HFONT MakeFont(int px, int weight = FW_NORMAL) {
    return CreateFontW(-px, 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET,
                       OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                       DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
}

static Gdiplus::Color GdipColor(COLORREF c) {
    return Gdiplus::Color(255, GetRValue(c), GetGValue(c), GetBValue(c));
}

// 按 alpha 遮罩给嵌入的黑白 PNG 图标染色；Bitmap 缓存至进程退出（晚于 GdiplusShutdown，故不主动析构）
static void DrawTintedPngIcon(HDC dc, int x, int y, int size, UINT resId, COLORREF color) {
    static Gdiplus::Bitmap* cache[3] = {nullptr, nullptr, nullptr};
    int slot = (resId == IDR_ICON_SETTINGS) ? 0 : ((resId == IDR_ICON_CLEAR) ? 1 : 2);
    if (!cache[slot]) {
        HRSRC hrs = FindResourceW(g_app.hInst, MAKEINTRESOURCE(resId), L"PNG");
        HGLOBAL hres = hrs ? LoadResource(g_app.hInst, hrs) : nullptr;
        DWORD bytes = hrs ? SizeofResource(g_app.hInst, hrs) : 0;
        const void* data = hres ? LockResource(hres) : nullptr;
        if (data && bytes > 0) {
            HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, bytes);
            if (hg) {
                void* dst = GlobalLock(hg);
                if (dst) {
                    memcpy(dst, data, bytes);
                    GlobalUnlock(hg);
                    IStream* stream = nullptr;
                    if (SUCCEEDED(CreateStreamOnHGlobal(hg, TRUE, &stream)) && stream) {
                        cache[slot] = Gdiplus::Bitmap::FromStream(stream);
                        stream->Release(); // 同时释放 hg
                    } else {
                        GlobalFree(hg);
                    }
                } else {
                    GlobalFree(hg);
                }
            }
        }
    }
    Gdiplus::Bitmap* bmp = cache[slot];
    if (!bmp || bmp->GetLastStatus() != Gdiplus::Ok) return;
    Gdiplus::Graphics gr(dc);
    if (gr.GetLastStatus() != Gdiplus::Ok) return;
    gr.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    gr.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
    gr.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHalf);

    Gdiplus::ImageAttributes ia;
    Gdiplus::ColorMatrix cm{};
    cm.m[0][0] = 0.0f; cm.m[1][1] = 0.0f; cm.m[2][2] = 0.0f;
    cm.m[3][3] = 1.0f; cm.m[4][4] = 1.0f;
    cm.m[0][4] = GetRValue(color) / 255.0f;
    cm.m[1][4] = GetGValue(color) / 255.0f;
    cm.m[2][4] = GetBValue(color) / 255.0f;
    ia.SetColorMatrix(&cm);

    Gdiplus::Rect dst(x, y, size, size);
    gr.DrawImage(bmp, dst, 0, 0, static_cast<INT>(bmp->GetWidth()), static_cast<INT>(bmp->GetHeight()),
                 Gdiplus::UnitPixel, &ia);
}

// GDI+ 抗锯齿圆角矩形：消除小圆角按钮/卡片/边框的阶梯锯齿
static void RoundedRect(HDC dc, RECT r, int diameter, COLORREF fill, COLORREF border) {
    int w = r.right - r.left, h = r.bottom - r.top;
    if (w <= 0 || h <= 0) return;
    Gdiplus::Graphics gr(dc);
    if (gr.GetLastStatus() != Gdiplus::Ok) return;
    gr.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    // 路径四边内缩 0.5px，使 1px 抗锯齿画笔完整落在窗口内，避免右/下边被裁掉
    float l = static_cast<float>(r.left) + 0.5f;
    float t = static_cast<float>(r.top) + 0.5f;
    float rr = static_cast<float>(r.right) - 0.5f;
    float bb = static_cast<float>(r.bottom) - 0.5f;
    float d = std::min(static_cast<float>(diameter) - 1.0f, std::min(rr - l, bb - t));
    Gdiplus::GraphicsPath path;
    path.AddArc(l, t, d, d, 180.0f, 90.0f);
    path.AddArc(rr - d, t, d, d, 270.0f, 90.0f);
    path.AddArc(rr - d, bb - d, d, d, 0.0f, 90.0f);
    path.AddArc(l, bb - d, d, d, 90.0f, 90.0f);
    path.CloseFigure();
    if (fill != CLR_NONE) {
        Gdiplus::SolidBrush brush(GdipColor(fill));
        gr.FillPath(&brush, &path);
    }
    if (border != CLR_NONE) {
        Gdiplus::Pen pen(GdipColor(border), 1.0f);
        gr.DrawPath(&pen, &path);
    }
}

static void PaintShelf(HDC dc) {
    RECT rc{};
    GetClientRect(g_app.hwndMain, &rc);
    int w = rc.right - rc.left, h = rc.bottom - rc.top;
    ThemeColors c = GetThemeColors();

    HDC mem = CreateCompatibleDC(dc);
    HBITMAP bmp = CreateCompatibleBitmap(dc, w, h);
    HGDIOBJ old = SelectObject(mem, bmp);
    HBRUSH bg = CreateSolidBrush(c.shelfBg);
    FillRect(mem, &rc, bg);
    DeleteObject(bg);

    // 1px 均匀细边框：GDI 精确像素对齐，避免 GDI+ 半像素羽化导致左/上偏粗
    HPEN borderPen = CreatePen(PS_SOLID, 1, c.shelfBorder);
    HGDIOBJ obp = SelectObject(mem, borderPen);
    HGDIOBJ obb = SelectObject(mem, GetStockObject(NULL_BRUSH));
    RoundRect(mem, 0, 0, w, h, CORNER_D, CORNER_D);
    SelectObject(mem, obb);
    SelectObject(mem, obp);
    DeleteObject(borderPen);

    // 顶栏：设置靠左 / 清空靠右，透明背景、无底色，20x20 图标在原命中区居中
    RECT rs = SettingsRect(w), rcl = ClearRect(w);
    constexpr int HEADER_ICON_SZ = 20;
    DrawTintedPngIcon(mem,
        rs.left + ((rs.right - rs.left) - HEADER_ICON_SZ) / 2,
        rs.top + ((rs.bottom - rs.top) - HEADER_ICON_SZ) / 2,
        HEADER_ICON_SZ, IDR_ICON_SETTINGS,
        g_app.hoverHeaderButton == 0 ? c.shelfText : c.shelfTextDim);
    DrawTintedPngIcon(mem,
        rcl.left + ((rcl.right - rcl.left) - HEADER_ICON_SZ) / 2,
        rcl.top + ((rcl.bottom - rcl.top) - HEADER_ICON_SZ) / 2,
        HEADER_ICON_SZ, IDR_ICON_CLEAR,
        g_app.hoverHeaderButton == 1 ? c.shelfText : c.shelfTextDim);

    // 分隔线（Margin 8,0）
    RECT div{8, HEADER_H, w - 8, HEADER_H + DIVIDER_H};
    HBRUSH db = CreateSolidBrush(c.divider);
    FillRect(mem, &div, db);
    DeleteObject(db);

    // 条目卡片：裁剪到内容区，按 scrollY 偏移；64x64 高清缩略图/图标 + 居中文件名 + 悬停右上角圆形删除按钮
    SaveDC(mem);
    IntersectClipRect(mem, 0, HEADER_H + DIVIDER_H, w, h);
    for (size_t i = 0; i < g_app.items.size(); ++i) {
        int top = CardTop(static_cast<int>(i));
        if (top >= h) break;
        if (top + CARD_H <= HEADER_H + DIVIDER_H) continue;
        RECT card = CardRect(static_cast<int>(i), w);
        bool hover = (g_app.hoverItem == static_cast<int>(i));
        RoundedRect(mem, card, CARD_CORNER_D, hover ? c.itemHover : c.itemBg, CLR_NONE);

        const auto& item = g_app.items[i];
        int iconX = card.left + ((card.right - card.left) - ICON_SIZE) / 2;
        int iconY = card.top + CARD_PAD_Y;
        int tw = 0, th = 0;
        if (item.kind == ShelfItemKind::Text) {
            // 纯文本条目：绘制文档线条图标（主题配色，不额外引入 PNG 资源）
            RECT badge{iconX + 8, iconY + 6, iconX + ICON_SIZE - 8, iconY + ICON_SIZE - 6};
            RoundedRect(mem, badge, 12, c.badgeBg, CLR_NONE);
            HPEN lp = CreatePen(PS_SOLID, 2, c.shelfTextDim);
            HGDIOBJ olp = SelectObject(mem, lp);
            int lx = badge.left + 7, rx = badge.right - 7;
            int ly = badge.top + 13;
            for (int row = 0; row < 3; ++row) {
                int lineRight = lx + static_cast<int>((rx - lx) * (row == 0 ? 1.0 : (row == 1 ? 0.8 : 0.55)));
                MoveToEx(mem, lx, ly + row * 10, nullptr);
                LineTo(mem, lineRight, ly + row * 10);
            }
            SelectObject(mem, olp);
            DeleteObject(lp);
        }
        const void* thumb = item.kind == ShelfItemKind::Text || item.paths.empty()
                            ? nullptr : GetThumbnailData(item.paths[0], tw, th);
        if (item.kind != ShelfItemKind::Text) {
            if (thumb) {
                // 后台异步取得的内容缩略图，高质量缩放到 64x64（保留 alpha）
                DrawThumbnailData(mem, iconX, iconY, ICON_SIZE, thumb, tw, th);
            } else {
                HICON icon = GetFileIcon(item.paths.empty() ? L"*" : item.paths[0], true);
                if (icon) {
                    DrawIconCropped(mem, iconX, iconY, ICON_SIZE, icon);
                } else {
                    RECT badge{iconX + 6, iconY + 10, iconX + ICON_SIZE - 6, iconY + ICON_SIZE - 10};
                    RoundedRect(mem, badge, 16, c.badgeBg, CLR_NONE);
                    HFONT bf = MakeFont(12);
                    HGDIOBJ obf = SelectObject(mem, bf);
                    SetBkMode(mem, TRANSPARENT);
                    SetTextColor(mem, c.shelfTextDim);
                    DrawTextW(mem, Tr(StrId::BadgeFile), -1, &badge, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
                    SelectObject(mem, obf);
                    DeleteObject(bf);
                }
            }
        }

        if (g_inlineEdit && static_cast<int>(i) == g_inlineEditIndex) continue; // 正在原地编辑，由 EDIT 子控件显示名称

        RECT tr{card.left + 2, card.top + CARD_PAD_Y + ICON_SIZE + 2,
                card.right - 2, card.top + CARD_PAD_Y + ICON_SIZE + 2 + CARD_TEXT_H};
        HFONT nf = MakeFont(12);
        HGDIOBJ onf = SelectObject(mem, nf);
        SetBkMode(mem, TRANSPARENT);
        SetTextColor(mem, c.shelfText);
        wstring shown = EllipsisMiddle(mem, ItemDisplayName(item), tr.right - tr.left);
        DrawTextW(mem, shown.c_str(), -1, &tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        SelectObject(mem, onf);
        DeleteObject(nf);

        if (hover) {
            RECT cr = CloseRect(static_cast<int>(i), w);
            int d = cr.right - cr.left;
            DrawTintedPngIcon(mem,
                cr.left + (d - 20) / 2,
                cr.top + ((cr.bottom - cr.top) - 20) / 2,
                20, IDR_ICON_REMOVE, c.shelfText);
        }
    }
    RestoreDC(mem, -1);

    BitBlt(dc, 0, 0, w, h, mem, 0, 0, SRCCOPY);
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteObject(mem);
}

// ==================== Tooltip ====================

constexpr int TOOLTIP_FONT_H = 14;
constexpr int TOOLTIP_PAD_X = 7;
constexpr int TOOLTIP_PAD_Y = 5;
constexpr int TOOLTIP_GAP = 8;

static wstring TooltipText() {
    wstring text;
    int idx = g_app.hoverItem;
    if (idx >= 0 && idx < static_cast<int>(g_app.items.size())) {
        const auto& item = g_app.items[idx];
        if (item.kind == ShelfItemKind::Text) {
            // 悬停展示完整纯文本（上限 8000 字符，避免极大 tooltip）
            text = item.textContent.substr(0, 8000);
            return text;
        }
        for (const auto& p : item.paths) {
            if (!text.empty()) text += L"\n";
            text += p;
        }
    }
    return text;
}

static HFONT CreateTooltipFont() {
    return CreateFontW(TOOLTIP_FONT_H, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
                       OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
                       DEFAULT_PITCH | FF_DONTCARE, L"Segoe UI");
}

static LRESULT CALLBACK TooltipWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rc{};
        GetClientRect(hwnd, &rc);
        ThemeColors c = GetThemeColors();
        RoundedRect(dc, rc, 12, c.shelfBg, c.shelfBorder);
        wstring text = TooltipText();
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, c.shelfText);
        HFONT f = CreateTooltipFont();
        HGDIOBJ of = SelectObject(dc, f);
        RECT tr{TOOLTIP_PAD_X, TOOLTIP_PAD_Y, rc.right - TOOLTIP_PAD_X, rc.bottom - TOOLTIP_PAD_Y};
        DrawTextW(dc, text.c_str(), -1, &tr, DT_LEFT | DT_TOP | DT_WORDBREAK);
        SelectObject(dc, of);
        DeleteObject(f);
        EndPaint(hwnd, &ps);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void HideTooltip() {
    KillTimer(g_app.hwndMain, IDT_TOOLTIP);
    if (g_app.hwndTooltip && IsWindowVisible(g_app.hwndTooltip))
        ShowWindow(g_app.hwndTooltip, SW_HIDE);
}

static void ShowTooltip() {
    int idx = g_app.hoverItem;
    if (idx < 0 || idx >= static_cast<int>(g_app.items.size())) return;
    KillTimer(g_app.hwndMain, IDT_TOOLTIP);
    RECT shelf{};
    GetWindowRect(g_app.hwndMain, &shelf);
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(MonitorFromRect(&shelf, MONITOR_DEFAULTTONEAREST), &mi);
    RECT work = mi.rcWork;
    int workW = work.right - work.left;
    int workH = work.bottom - work.top;
    int maxW = std::max(120, std::min(520, workW - 2 * TOOLTIP_GAP - 2 * TOOLTIP_PAD_X));
    int maxH = std::max(80, workH - 2 * TOOLTIP_GAP - 2 * TOOLTIP_PAD_Y);

    HDC dc = GetDC(g_app.hwndTooltip);
    HFONT f = CreateTooltipFont();
    HGDIOBJ of = SelectObject(dc, f);
    wstring text = TooltipText();
    RECT tr{0, 0, maxW, maxH};
    DrawTextW(dc, text.c_str(), -1, &tr, DT_LEFT | DT_TOP | DT_WORDBREAK | DT_CALCRECT);
    int w = std::min(static_cast<int>(tr.right) + 2 * TOOLTIP_PAD_X, workW - 2 * TOOLTIP_GAP);
    int h = std::min(static_cast<int>(tr.bottom) + 2 * TOOLTIP_PAD_Y, workH - 2 * TOOLTIP_GAP);
    SelectObject(dc, of);
    DeleteObject(f);
    ReleaseDC(g_app.hwndTooltip, dc);

    // 悬停点是暂存窗客户区坐标，必须转换为屏幕坐标后再与 GetWindowRect 结果一起定位
    POINT pt = g_app.hoverPoint;
    ClientToScreen(g_app.hwndMain, &pt);

    // 智能侧边：优先放在暂存区外侧空间较大的一边（右停靠→左侧），不足则翻到另一侧
    bool preferLeft = (work.right - shelf.right) <= (shelf.left - work.left);
    int x = preferLeft ? shelf.left - TOOLTIP_GAP - w : shelf.right + TOOLTIP_GAP;
    if (preferLeft && x < work.left + TOOLTIP_GAP) x = shelf.right + TOOLTIP_GAP;
    if (!preferLeft && x + w > work.right - TOOLTIP_GAP) x = shelf.left - TOOLTIP_GAP - w;
    if (x < work.left + TOOLTIP_GAP) x = work.left + TOOLTIP_GAP;
    if (x + w > work.right - TOOLTIP_GAP) x = work.right - TOOLTIP_GAP - w;

    int y = pt.y;
    if (y < work.top + TOOLTIP_GAP) y = work.top + TOOLTIP_GAP;
    if (y + h > work.bottom - TOOLTIP_GAP) y = work.bottom - TOOLTIP_GAP - h;

    SetWindowPos(g_app.hwndTooltip, HWND_TOPMOST, x, y, w, h,
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
    InvalidateRect(g_app.hwndTooltip, nullptr, TRUE);
}

// ==================== 条目操作 ====================

void ShelfAddPaths(const vector<wstring>& rawPaths) {
    std::set<wstring> existing;
    for (const auto& item : g_app.items)
        for (const auto& p : item.paths) existing.insert(NormalizePath(p));

    vector<wstring> fresh;
    for (const auto& p : rawPaths) {
        wstring norm = NormalizePath(p);
        if (norm.empty() || existing.count(norm)) continue;
        existing.insert(norm);
        fresh.push_back(norm);
    }
    if (fresh.empty()) return;

    vector<ShelfItem> added;
    if (g_app.settings.groupMultipleFiles) {
        ShelfItem group;
        group.paths = fresh;
        group.displayName = fresh.size() == 1 ? FileNameOf(fresh[0]) : GroupDisplayName(fresh.size());
        added.push_back(std::move(group));
    } else {
        for (const auto& p : fresh) {
            ShelfItem item;
            item.paths.push_back(p);
            item.displayName = FileNameOf(p);
            added.push_back(std::move(item));
        }
    }
    g_app.items.insert(g_app.items.begin(), added.begin(), added.end());
    g_app.scrollY = 0;
    for (const auto& it : added)
        if (!it.paths.empty()) RequestThumbnail(it.paths[0]);
    SaveItems();
    RecomputeShelfRects();
    KillTimer(g_app.hwndHost, IDT_HIDE_CHECK);
    g_app.emptyHideLeaveStart = 0;
    // 兜底：若拖拽结束消息先于 Drop 到达并收起了窗口，这里重新显示条目
    DebugLog("ShelfAddPaths count=%zu", fresh.size());
    if (!g_app.shelfVisible) ShowShelf(false);
    else RefreshShelf();
}

void ShelfAddText(const wstring& raw) {
    wstring text = raw.substr(0, MAX_DRAG_TEXT_LEN);
    if (text.empty()) return;
    for (const auto& item : g_app.items) {
        if (item.kind == ShelfItemKind::Text && item.textContent == text) return; // 去重
    }
    ShelfItem item;
    item.kind = ShelfItemKind::Text;
    item.textContent = text;
    item.displayName = TextSummaryLine(text);
    if (item.displayName.empty()) item.displayName = L" ";
    g_app.items.insert(g_app.items.begin(), std::move(item));
    g_app.scrollY = 0;
    g_app.hoverItem = g_app.hoverClose = -1;
    SaveItems();
    RecomputeShelfRects();
    KillTimer(g_app.hwndHost, IDT_HIDE_CHECK);
    g_app.emptyHideLeaveStart = 0;
    DebugLog("ShelfAddText len=%zu", text.size());
    if (!g_app.shelfVisible) ShowShelf(false);
    else RefreshShelf();
}

// 清理指向已删除文件的条目；分组条目仅移除缺失路径并同步「N 个项目」名称
void PruneMissingItems() {
    // 先只读扫描：全部路径都有效时立即返回，避免无谓拷贝/移动（也不动 g_app.items）
    bool anyMissing = false;
    for (const auto& item : g_app.items) {
        if (item.kind == ShelfItemKind::Text) continue;
        for (const auto& p : item.paths) {
            if (!PathExists(p)) { anyMissing = true; break; }
        }
        if (anyMissing) break;
    }
    if (!anyMissing) return;

    bool changed = false;
    vector<ShelfItem> kept;
    kept.reserve(g_app.items.size());
    for (auto& item : g_app.items) {
        size_t origCount = item.paths.size();
        vector<wstring> alive;
        alive.reserve(origCount);
        for (const auto& p : item.paths) {
            if (PathExists(p)) alive.push_back(p);
            else changed = true;
        }
        if (alive.empty()) continue;
        if (alive.size() != origCount) {
            item.paths = std::move(alive);
            item.displayName = item.paths.size() == 1
                ? FileNameOf(item.paths[0])
                : GroupDisplayName(item.paths.size());
        }
        kept.push_back(std::move(item));
    }
    if (!changed) return;
    DebugLog("PruneMissingItems items %zu -> %zu", g_app.items.size(), kept.size());
    g_app.items = std::move(kept);
    g_app.scrollY = 0;
    g_app.hoverItem = g_app.hoverClose = -1;
    g_app.contextItem = -1;
    SaveItems();
    RecomputeShelfRects();
    RefreshShelf();
    if (g_app.items.empty()) ScheduleEmptyHideCheck();
}

void ShelfRemoveItem(int index) {
    if (index < 0 || index >= static_cast<int>(g_app.items.size())) return;
    g_app.items.erase(g_app.items.begin() + index);
    SaveItems();
    RecomputeShelfRects();
    RefreshShelf();
    if (g_app.items.empty()) ScheduleEmptyHideCheck();
}

bool CursorInShelf() {
    if (!g_app.hwndMain) return false;
    POINT pt{};
    GetCursorPos(&pt);
    RECT r{};
    GetWindowRect(g_app.hwndMain, &r);
    return PtInRect(&r, pt) != FALSE;
}

void ShelfClear() {
    g_app.items.clear();
    SaveItems();
    RecomputeShelfRects();
    RefreshShelf();
    // 清空后不立即消失：鼠标离开暂存区满 2 秒后再收起
    ScheduleEmptyHideCheck();
}

void ShelfOpenContaining(int index) {
    if (index < 0 || index >= static_cast<int>(g_app.items.size())) return;
    if (g_app.items[index].kind != ShelfItemKind::File) return;
    for (const auto& path : g_app.items[index].paths) {
        wstring parent = path;
        size_t pos = parent.find_last_of(L"\\/");
        if (pos == wstring::npos) continue;
        wstring dir = parent.substr(0, pos);
        PIDLIST_ABSOLUTE folder = ILCreateFromPathW(dir.c_str());
        if (!folder) continue;
        PIDLIST_ABSOLUTE child = ILCreateFromPathW(path.c_str());
        if (child) {
            SHOpenFolderAndSelectItems(folder, 1, const_cast<PCUITEMID_CHILD_ARRAY>(&child), 0);
            ILFree(child);
        } else {
            SHOpenFolderAndSelectItems(folder, 0, nullptr, 0);
        }
        ILFree(folder);
    }
}

void ShelfCopyToClipboard(int index) {
    if (index < 0 || index >= static_cast<int>(g_app.items.size())) return;
    const auto& item = g_app.items[index];
    if (item.kind == ShelfItemKind::Text) {
        size_t bytes = (item.textContent.size() + 1) * sizeof(wchar_t);
        HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
        if (!mem) return;
        if (wchar_t* dst = static_cast<wchar_t*>(GlobalLock(mem))) {
            memcpy(dst, item.textContent.c_str(), bytes);
            GlobalUnlock(mem);
            if (OpenClipboard(g_app.hwndMain)) {
                EmptyClipboard();
                if (SetClipboardData(CF_UNICODETEXT, mem)) {
                    CloseClipboard();
                    DebugLog("CopyText idx=%d len=%zu", index, item.textContent.size());
                    return;
                }
                CloseClipboard();
            }
        }
        GlobalFree(mem);
        return;
    }
    const auto& paths = item.paths;
    size_t bytes = sizeof(DROPFILES);
    for (const auto& p : paths) bytes += (p.size() + 1) * sizeof(wchar_t);
    bytes += sizeof(wchar_t);
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!mem) return;
    auto* df = static_cast<DROPFILES*>(GlobalLock(mem));
    if (df) {
        ZeroMemory(df, bytes);
        df->pFiles = sizeof(DROPFILES);
        df->fWide = TRUE;
        wchar_t* dst = reinterpret_cast<wchar_t*>(reinterpret_cast<BYTE*>(df) + sizeof(DROPFILES));
        for (const auto& p : paths) {
            memcpy(dst, p.c_str(), (p.size() + 1) * sizeof(wchar_t));
            dst += p.size() + 1;
        }
        *dst = L'\0';
        GlobalUnlock(mem);
        if (OpenClipboard(g_app.hwndMain)) {
            EmptyClipboard();
            SetClipboardData(CF_HDROP, mem);
            CloseClipboard();
            return;
        }
    }
    GlobalFree(mem);
}

void ShelfCopyFullPathToClipboard(int index) {
    if (index < 0 || index >= static_cast<int>(g_app.items.size())) return;
    if (g_app.items[index].kind != ShelfItemKind::File) return;
    const auto& paths = g_app.items[index].paths;
    if (paths.size() != 1) return;
    const wstring& path = paths[0];
    size_t bytes = (path.size() + 1) * sizeof(wchar_t);
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!mem) return;
    if (wchar_t* dst = static_cast<wchar_t*>(GlobalLock(mem))) {
        memcpy(dst, path.c_str(), bytes);
        GlobalUnlock(mem);
        if (OpenClipboard(g_app.hwndMain)) {
            EmptyClipboard();
            if (SetClipboardData(CF_UNICODETEXT, mem)) {
                CloseClipboard();
                DebugLog("CopyFullPath idx=%d len=%zu", index, path.size());
                return;
            }
            CloseClipboard();
        }
    }
    GlobalFree(mem);
}

// ==================== 条目原地重命名（卡片文字行内编辑） ====================

static WNDPROC g_inlineEditOldProc = nullptr;
static HFONT g_inlineEditFont = nullptr;
static HBRUSH g_inlineEditBg = nullptr;
static bool g_inlineModalGuard = false;
static LONG_PTR g_inlineOrigExStyle = 0;

static void InlineEditFinish(bool commit);

static LRESULT CALLBACK InlineEditProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_KEYDOWN:
            if (wp == VK_RETURN) { InlineEditFinish(true); return 0; }
            if (wp == VK_ESCAPE) { InlineEditFinish(false); return 0; }
            break;
        case WM_CHAR:
            if (wp == L'\\' || wp == L'/') { MessageBeep(MB_ICONERROR); return 0; }
            break;
        case WM_KILLFOCUS:
            if (!g_inlineModalGuard) InlineEditFinish(false);
            return 0;
    }
    return CallWindowProcW(g_inlineEditOldProc, hwnd, msg, wp, lp);
}

static void InlineEditFinish(bool commit) {
    HWND edit = g_inlineEdit;
    int idx = g_inlineEditIndex;
    if (!edit) return;

    wchar_t buf[MAX_PATH * 2] = {};
    if (commit) GetWindowTextW(edit, buf, MAX_PATH * 2);
    wstring val = buf;
    if (commit && (val.empty() || val.find(L'\\') != wstring::npos ||
                   val.find(L'/') != wstring::npos)) {
        g_inlineModalGuard = true;
        MessageBoxW(g_app.hwndMain, Tr(StrId::ErrInvalidName), Tr(StrId::RenameTitle),
                    MB_OK | MB_ICONWARNING);
        g_inlineModalGuard = false;
        SetFocus(edit);
        SendMessageW(edit, EM_SETSEL, 0, -1);
        return;
    }

    // 先清状态，避免 DestroyWindow 期间的消息重入
    g_inlineEdit = nullptr;
    g_inlineEditIndex = -1;
    if (g_inlineEditOldProc) {
        SetWindowLongPtrW(edit, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(g_inlineEditOldProc));
        g_inlineEditOldProc = nullptr;
    }
    DestroyWindow(edit);
    if (g_inlineEditFont) { DeleteObject(g_inlineEditFont); g_inlineEditFont = nullptr; }
    if (g_inlineEditBg) { DeleteObject(g_inlineEditBg); g_inlineEditBg = nullptr; }
    SetWindowLongPtrW(g_app.hwndMain, GWL_EXSTYLE, g_inlineOrigExStyle);
    g_app.contextMenuOpen = false;
    HideTooltip();
    InvalidateRect(g_app.hwndMain, nullptr, FALSE);

    if (!commit || idx < 0 || idx >= static_cast<int>(g_app.items.size())) return;
    auto& item = g_app.items[idx];
    if (item.paths.size() != 1) return;
    wstring oldPath = item.paths[0];
    size_t pos = oldPath.find_last_of(L"\\/");
    if (pos == wstring::npos) return;
    wstring parent = oldPath.substr(0, pos + 1);
    wstring oldName = oldPath.substr(pos + 1);
    if (val == oldName) return;
    wstring newPath = parent + val;
    if (!MoveFileW(oldPath.c_str(), newPath.c_str())) {
        MessageBoxW(g_app.hwndMain, Tr(StrId::RenameFailed), L"Yoink For Windows", MB_ICONWARNING);
        return;
    }
    item.paths[0] = NormalizePath(newPath);
    item.displayName = val;
    RequestThumbnail(item.paths[0]);
    SaveItems();
    RefreshShelf();
}

void ShelfRename(int index) {
    if (g_inlineEdit) InlineEditFinish(false);
    if (index < 0 || index >= static_cast<int>(g_app.items.size())) return;
    if (g_app.items[index].kind != ShelfItemKind::File) return;
    if (g_app.items[index].paths.size() != 1) return;

    int w = g_app.settings.shelfWidth;
    RECT card = CardRect(index, w);
    RECT tr{card.left + 2, card.top + CARD_PAD_Y + ICON_SIZE + 2,
            card.right - 2, card.top + CARD_PAD_Y + ICON_SIZE + 2 + CARD_TEXT_H + 2};
    ThemeColors c = GetThemeColors();
    g_inlineEditFont = MakeFont(12);
    g_inlineEditBg = CreateSolidBrush(c.itemBg);
    // 暂存窗平时为 WS_EX_NOACTIVATE，编辑期间临时允许激活以获得键盘焦点
    g_inlineOrigExStyle = GetWindowLongPtrW(g_app.hwndMain, GWL_EXSTYLE);
    SetWindowLongPtrW(g_app.hwndMain, GWL_EXSTYLE,
                      g_inlineOrigExStyle & ~static_cast<LONG_PTR>(WS_EX_NOACTIVATE));
    g_inlineEdit = CreateWindowExW(0, L"EDIT", g_app.items[index].displayName.c_str(),
                                   WS_CHILD | WS_VISIBLE | WS_BORDER | ES_AUTOHSCROLL | ES_NOHIDESEL,
                                   tr.left, tr.top, tr.right - tr.left, tr.bottom - tr.top,
                                   g_app.hwndMain, nullptr, g_app.hInst, nullptr);
    if (!g_inlineEdit) {
        SetWindowLongPtrW(g_app.hwndMain, GWL_EXSTYLE, g_inlineOrigExStyle);
        DeleteObject(g_inlineEditFont); g_inlineEditFont = nullptr;
        DeleteObject(g_inlineEditBg); g_inlineEditBg = nullptr;
        return;
    }
    SendMessageW(g_inlineEdit, WM_SETFONT, reinterpret_cast<WPARAM>(g_inlineEditFont), TRUE);
    g_inlineEditIndex = index;
    g_inlineEditOldProc = reinterpret_cast<WNDPROC>(SetWindowLongPtrW(
        g_inlineEdit, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(InlineEditProc)));
    g_app.contextMenuOpen = true;
    HideTooltip();
    KillTimer(g_app.hwndMain, IDT_TOOLTIP);
    SetForegroundWindow(g_app.hwndMain);
    SetFocus(g_inlineEdit);
    SendMessageW(g_inlineEdit, EM_SETSEL, 0, -1); // 全选整个名称
    InvalidateRect(g_app.hwndMain, nullptr, FALSE);
}

// 判断这次拖放是否真的「拖出暂存区并松开鼠标放下」：
// SHDoDragDrop 同步返回即鼠标已抬起；还需排除 ESC 取消、未放置以及又放回暂存区的情况
static bool DragOutSucceeded(HRESULT dropHr, DWORD effect) {
    if (dropHr != DRAGDROP_S_DROP || effect == DROPEFFECT_NONE) return false;
    POINT pt{};
    RECT rc{};
    if (GetCursorPos(&pt) && g_app.hwndMain && IsWindow(g_app.hwndMain) &&
        GetWindowRect(g_app.hwndMain, &rc) && PtInRect(&rc, pt)) {
        return false; // 松手位置仍在暂存区内，未真正拖出
    }
    return true;
}

// 按内容/路径定位条目并移除：拖出期间列表可能被其他异步操作改变，不能直接使用旧索引
static void RemoveShelfItemByIdentity(const ShelfItem& item) {
    for (size_t i = 0; i < g_app.items.size(); ++i) {
        const ShelfItem& cur = g_app.items[i];
        if (cur.kind != item.kind) continue;
        bool same = false;
        if (item.kind == ShelfItemKind::Text) {
            same = cur.textContent == item.textContent;
        } else {
            same = cur.paths.size() == item.paths.size();
            for (size_t j = 0; same && j < item.paths.size(); ++j)
                same = NormalizePath(cur.paths[j]) == NormalizePath(item.paths[j]);
        }
        if (same) { ShelfRemoveItem(static_cast<int>(i)); return; }
    }
}

void ShelfDragOut(int index, DWORD keyState) {
    if (index < 0 || index >= static_cast<int>(g_app.items.size())) return;
    ShelfItem item = g_app.items[index];
    bool keep = g_app.settings.keepItemAfterDragOut;
    if (item.kind == ShelfItemKind::Text) {
        // 纯文本条目：以 CF_UNICODETEXT 拖出，目标决定放置；文本始终为复制语义
        ShelfTextDataObject dataObj(item.textContent);
        DWORD allowed = DROPEFFECT_COPY;
        (void)keyState;
        DWORD effect = DROPEFFECT_NONE;
        HRESULT dropHr = SHDoDragDrop(g_app.hwndMain, &dataObj, nullptr, allowed, &effect);
        DebugLog("SHDoDragDrop(text) hr=0x%08X effect=%u", static_cast<unsigned>(dropHr), effect);
        // SHDoDragDrop 同步返回即拖放结束（鼠标抬起）；仅在真正拖出暂存区并放下后移除
        if (!keep && DragOutSucceeded(dropHr, effect)) RemoveShelfItemByIdentity(item);
        return;
    }
    vector<PIDLIST_ABSOLUTE> pidls;
    bool ok = true;
    for (const auto& p : item.paths) {
        PIDLIST_ABSOLUTE pidl = nullptr;
        HRESULT parseHr = SHParseDisplayName(p.c_str(), nullptr, &pidl, 0, nullptr);
        if (parseHr != S_OK || !pidl) {
            DebugLog("ShelfDragOut SHParseDisplayName failed hr=0x%08X path=%s",
                     static_cast<unsigned>(parseHr), WideToUtf8(p).c_str());
            ok = false;
            break;
        }
        pidls.push_back(pidl);
    }
    if (!ok) {
        // 路径失效：直接移除该条目（降级策略）
        ShelfRemoveItem(index);
        for (auto pidl : pidls) ILFree(pidl);
        return;
    }

    IDataObject* dataObj = nullptr;
    GUID iid = kIID_IDataObject;
    vector<wstring> parents;
    for (const auto& p : item.paths) {
        wstring dir = p.substr(0, p.find_last_of(L"\\/"));
        if (std::find(parents.begin(), parents.end(), dir) == parents.end()) parents.push_back(dir);
    }
    HRESULT hr = E_FAIL;
    PIDLIST_ABSOLUTE parentPidl = nullptr;
    if (parents.size() == 1 && SHParseDisplayName(parents[0].c_str(), nullptr, &parentPidl, 0, nullptr) == S_OK) {
        vector<LPCITEMIDLIST> children;
        for (auto pidl : pidls) children.push_back(ILFindLastID(pidl));
        hr = SHCreateDataObject(parentPidl, static_cast<UINT>(children.size()), children.data(),
                                nullptr, iid, reinterpret_cast<void**>(&dataObj));
    } else {
        vector<LPCITEMIDLIST> absPidls(pidls.begin(), pidls.end());
        hr = SHCreateDataObject(nullptr, static_cast<UINT>(absPidls.size()), absPidls.data(),
                                nullptr, iid, reinterpret_cast<void**>(&dataObj));
    }
    if (FAILED(hr) || !dataObj) {
        DebugLog("ShelfDragOut SHCreateDataObject failed hr=0x%08X", static_cast<unsigned>(hr));
        for (auto pidl : pidls) ILFree(pidl);
        if (parentPidl) ILFree(parentPidl);
        ShelfRemoveItem(index);
        return;
    }

    // 不再限制为「仅复制」：全部效果放开，由目标程序决定复制/移动/链接；
    // 勾选保留时按「拖出成功后路径失效则移除条目」判定，不勾选则在拖放结束（鼠标抬起）后移除。
    (void)keyState;
    DWORD allowed = DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK;

    DWORD effect = DROPEFFECT_NONE;
    // pDropSource 传 nullptr 使用 Shell 内置拖放源，显示大缩略图与「复制到/移动到 XXX」提示
    HRESULT dropHr = SHDoDragDrop(g_app.hwndMain, dataObj, nullptr, allowed, &effect);
    DebugLog("SHDoDragDrop hr=0x%08X effect=%u allowed=0x%X",
             static_cast<unsigned>(dropHr), effect, allowed);

    dataObj->Release();
    if (parentPidl) ILFree(parentPidl);
    for (auto pidl : pidls) ILFree(pidl);

    // 不勾选保留：真正拖出暂存区并松开鼠标放下后才移除条目
    if (!keep) {
        if (DragOutSucceeded(dropHr, effect)) RemoveShelfItemByIdentity(item);
    } else if (dropHr == DRAGDROP_S_DROP) {
        // 降级策略：拖出结束后若路径失效则移除条目
        bool invalid = false;
        for (const auto& p : item.paths) {
            if (!PathExists(p)) { invalid = true; break; }
        }
        if (invalid) RemoveShelfItemByIdentity(item);
    }
}

void ShelfShowContextMenu(int index, POINT pt) {
    if (index < 0 || index >= static_cast<int>(g_app.items.size())) return;
    g_app.contextItem = index;
    const auto& item = g_app.items[index];
    bool isText = item.kind == ShelfItemKind::Text;
    bool singleFile = !isText && item.paths.size() == 1;
    HMENU menu = CreatePopupMenu();
    AppendMenuW(menu, isText ? MF_GRAYED : MF_STRING, IDM_ITEM_OPEN, Tr(StrId::MenuOpenLocation));
    AppendMenuW(menu, MF_STRING, IDM_ITEM_COPY,
                isText ? Tr(StrId::MenuCopyText) : Tr(StrId::MenuCopy));
    AppendMenuW(menu, singleFile ? MF_STRING : MF_GRAYED,
                IDM_ITEM_COPY_PATH, Tr(StrId::MenuCopyPath));
    AppendMenuW(menu, singleFile ? MF_STRING : MF_GRAYED,
                IDM_ITEM_RENAME, Tr(StrId::RenameTitle));
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, IDM_ITEM_REMOVE, Tr(StrId::MenuRemove));
    g_app.contextMenuOpen = true;
    SetForegroundWindow(g_app.hwndMain);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON, pt.x, pt.y, 0, g_app.hwndMain, nullptr);
    PostMessageW(g_app.hwndMain, WM_NULL, 0, 0);
    g_app.contextMenuOpen = false;
    DestroyMenu(menu);
}

// ==================== 暂存窗消息处理 ====================

static LRESULT CALLBACK ShelfWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE:
            RegisterDragDrop(hwnd, &g_shelfTarget);
            return 0;
        case WM_SIZE:
            if (g_inlineEdit) InlineEditFinish(false);
            ApplyRoundRegion(hwnd, LOWORD(lp), HIWORD(lp));
            return 0;
        case WM_CTLCOLOREDIT:
            if (g_inlineEdit && reinterpret_cast<HWND>(lp) == g_inlineEdit) {
                HDC dc = reinterpret_cast<HDC>(wp);
                SetBkMode(dc, TRANSPARENT);
                SetTextColor(dc, GetThemeColors().shelfText);
                return reinterpret_cast<LRESULT>(g_inlineEditBg);
            }
            break;
        case WM_DESTROY:
            RevokeDragDrop(hwnd);
            return 0;
        case WM_PAINT: {
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(hwnd, &ps);
            PaintShelf(dc);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_TIMER:
            if (wp == IDT_TOOLTIP) { ShowTooltip(); return 0; }
            if (wp == IDT_ANIM) {
                g_app.animFrame++;
                double t = std::min(1.0, g_app.animFrame / 12.0);
                // 平滑 ease-out，单调到位、无过冲与回弹
                double e = 1.0 - (1.0 - t) * (1.0 - t);
                int x = g_app.animFrom.left + static_cast<int>((g_app.animTo.left - g_app.animFrom.left) * e);
                int y = g_app.animFrom.top + static_cast<int>((g_app.animTo.top - g_app.animFrom.top) * e);
                int w = g_app.animTo.right - g_app.animTo.left;
                int h = g_app.animTo.bottom - g_app.animTo.top;
                SetWindowPos(hwnd, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
                if (t >= 1.0) {
                    KillTimer(hwnd, IDT_ANIM);
                    g_app.animating = false;
                    if (g_animHide) ShowWindow(hwnd, SW_HIDE);
                    else RefreshShelf();
                }
                return 0;
            }
            return 0;

        case WM_MOUSEMOVE: {
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            int idx = -1;
            int hit = HitTest(pt, idx);
            int newItem = (hit == 3 || hit == 4) ? idx : -1;
            int newClose = (hit == 4) ? idx : -1;
            int newHeader = (hit == 1) ? 0 : ((hit == 2) ? 1 : -1);
            bool changed = (newItem != g_app.hoverItem || newClose != g_app.hoverClose || newHeader != g_app.hoverHeaderButton);
            g_app.hoverItem = newItem;
            g_app.hoverClose = newClose;
            g_app.hoverHeaderButton = newHeader;
            g_app.hoverPoint = pt;
            if (changed) {
                HideTooltip();
                if (newItem >= 0 && newClose < 0)
                    SetTimer(hwnd, IDT_TOOLTIP, 500, nullptr);
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
            TrackMouseEvent(&tme);
            return 0;
        }
        case WM_MOUSELEAVE:
            g_app.hoverItem = g_app.hoverClose = g_app.hoverHeaderButton = -1;
            HideTooltip();
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        case WM_MOUSEWHEEL: {
            int delta = GET_WHEEL_DELTA_WPARAM(wp);
            if (delta == 0) return 0;
            int before = g_app.scrollY;
            int step = static_cast<int>(std::round(
                delta * WHEEL_SCROLL_PX / static_cast<double>(WHEEL_DELTA)));
            g_app.scrollY -= step;
            ClampScrollY();
            DebugLog("MouseWheel delta=%d scrollY=%d max=%d h=%d",
                     delta, g_app.scrollY, MaxScrollY(),
                     g_app.dockRect.bottom - g_app.dockRect.top);
            if (g_app.scrollY != before) {
                if (g_inlineEdit) InlineEditFinish(false);
                HideTooltip();
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        }
        case WM_LBUTTONDOWN: {
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            int idx = -1;
            int hit = HitTest(pt, idx);
            HideTooltip();
            if (hit == 1) { PostHostMessage(WM_APP_SHOW_SETTINGS); return 0; }
            if (hit == 2) { ShelfClear(); return 0; }
            if (hit == 4) { ShelfRemoveItem(idx); return 0; }
            if (hit == 3) {
                g_dragItem = idx;
                ShelfDragOut(idx, static_cast<DWORD>(wp));
            }
            return 0;
        }
        case WM_RBUTTONDOWN: {
            POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            int idx = -1;
            int hit = HitTest(pt, idx);
            if (hit == 3 || hit == 4) {
                ClientToScreen(hwnd, &pt);
                ShelfShowContextMenu(idx, pt);
            }
            return 0;
        }
        case WM_COMMAND: {
            int idx = g_app.contextItem;
            switch (LOWORD(wp)) {
                case IDM_ITEM_OPEN: ShelfOpenContaining(idx); break;
                case IDM_ITEM_COPY: ShelfCopyToClipboard(idx); break;
                case IDM_ITEM_COPY_PATH: ShelfCopyFullPathToClipboard(idx); break;
                case IDM_ITEM_RENAME: ShelfRename(idx); break;
                case IDM_ITEM_REMOVE: ShelfRemoveItem(idx); break;
            }
            return 0;
        }
        case WM_APP_TOOLTIP_TICK:
            ShowTooltip();
            return 0;
        case WM_APP_THUMB_READY:
            if (TakeReadyThumbnails()) InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool RegisterShelfWindowClass() {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = ShelfWndProc;
    wc.hInstance = g_app.hInst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"YoinkForWindowsShelfWindow";
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;

    WNDCLASSEXW tc{};
    tc.cbSize = sizeof(tc);
    tc.lpfnWndProc = TooltipWndProc;
    tc.hInstance = g_app.hInst;
    tc.lpszClassName = L"YoinkForWindowsTooltipWindow";
    if (!RegisterClassExW(&tc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    return true;
}

bool CreateShelfWindow() {
    const DWORD ex = WS_EX_LAYERED | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST;
    g_app.hwndMain = CreateWindowExW(ex, L"YoinkForWindowsShelfWindow", L"Yoink For Windows",
                                     WS_POPUP, 0, 0, g_app.settings.shelfWidth, HEADER_H + 8,
                                     nullptr, nullptr, g_app.hInst, nullptr);
    if (!g_app.hwndMain) return false;
    SetLayeredWindowAttributes(g_app.hwndMain, 0, 242, LWA_ALPHA);
    g_app.hwndTooltip = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST,
                                       L"YoinkForWindowsTooltipWindow", L"", WS_POPUP,
                                       0, 0, 10, 10, nullptr, nullptr, g_app.hInst, nullptr);
    RecomputeShelfRects();
    return true;
}

void RefreshShelf() {
    if (!g_app.hwndMain) return;
    if (g_inlineEdit) InlineEditFinish(false);
    // 动画期间只重绘内容，不改动窗口位置/尺寸，避免与插值冲突产生弹跳
    if (g_app.animating) {
        InvalidateRect(g_app.hwndMain, nullptr, FALSE);
        return;
    }
    RecomputeShelfRects();
    int w = g_app.dockRect.right - g_app.dockRect.left;
    int h = g_app.dockRect.bottom - g_app.dockRect.top;
    if (g_app.shelfVisible) {
        SetWindowPos(g_app.hwndMain, nullptr, g_app.dockRect.left, g_app.dockRect.top, w, h,
                     SWP_NOZORDER | SWP_NOACTIVATE);
    } else {
        SetWindowPos(g_app.hwndMain, nullptr, 0, 0, w, h, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    InvalidateRect(g_app.hwndMain, nullptr, FALSE);
}

void ShowShelf(bool animate) {
    if (!g_app.hwndMain) return;
    DebugLog("ShowShelf animate=%d visible=%d", animate ? 1 : 0, g_app.shelfVisible ? 1 : 0);
    HideTooltip();
    // 暂存区已显示时不再重播滑入动画，也不改变当前位置
    if (g_app.shelfVisible) return;
    // 若正在收起动画途中重新显示，从当前位置平滑滑回，避免打断后从隐藏位重新滑入
    bool wasHiding = g_app.animating && g_animHide;
    RECT cur{};
    if (wasHiding) GetWindowRect(g_app.hwndMain, &cur);
    KillTimer(g_app.hwndMain, IDT_ANIM);
    KillTimer(g_app.hwndHost, IDT_HIDE_CHECK);
    g_app.emptyHideLeaveStart = 0;
    g_app.animating = false;
    RecomputeShelfRects();
    int w = g_app.dockRect.right - g_app.dockRect.left;
    int h = g_app.dockRect.bottom - g_app.dockRect.top;
    g_app.shelfVisible = true;
    if (animate) {
        g_app.animating = true;
        g_animHide = false;
        g_app.animFrom = wasHiding ? cur : g_app.hiddenRect;
        g_app.animTo = g_app.dockRect;
        g_app.animFrame = 0;
        SetWindowPos(g_app.hwndMain, nullptr, g_app.animFrom.left, g_app.animFrom.top, w, h,
                     SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        SetTimer(g_app.hwndMain, IDT_ANIM, 16, nullptr);
    } else {
        SetWindowPos(g_app.hwndMain, nullptr, g_app.dockRect.left, g_app.dockRect.top, w, h,
                     SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
    }
    InvalidateRect(g_app.hwndMain, nullptr, FALSE);
}

void HideShelf(bool animate) {
    if (!g_app.hwndMain || !g_app.shelfVisible) return;
    if (g_inlineEdit) InlineEditFinish(false);
    HideTooltip();
    KillTimer(g_app.hwndMain, IDT_ANIM);
    KillTimer(g_app.hwndHost, IDT_HIDE_CHECK);
    g_app.emptyHideLeaveStart = 0;
    g_app.animating = false;
    g_app.shelfVisible = false;
    g_app.hoverItem = g_app.hoverClose = g_app.hoverHeaderButton = -1;
    if (animate) {
        g_app.animating = true;
        RECT cur{};
        GetWindowRect(g_app.hwndMain, &cur);
        g_animHide = true;
        g_app.animFrom = cur;
        g_app.animTo = g_app.hiddenRect;
        g_app.animFrame = 0;
        SetTimer(g_app.hwndMain, IDT_ANIM, 16, nullptr);
    } else {
        ShowWindow(g_app.hwndMain, SW_HIDE);
    }
}

} // namespace fdrag
