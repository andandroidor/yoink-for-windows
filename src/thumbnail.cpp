#include "app.h"
#include <gdiplus.h>
#include <algorithm>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace fdrag {

// Shell 内容缩略图接口（与旧 C# 版一致：SHCreateItemFromParsingName 位于 shell32.dll）
struct IShellItemImageFactory : public IUnknown {
    virtual HRESULT STDMETHODCALLTYPE GetImage(SIZE size, DWORD flags, HBITMAP* phbm) = 0;
};
// SDK shobjidl_core.h: IShellItemImageFactory = bcc18b79-ba16-442f-80c4-8a59c30c463b
static const GUID kIID_IShellItemImageFactory = {
    0xbcc18b79, 0xba16, 0x442f, {0x80, 0xc4, 0x8a, 0x59, 0xc3, 0x0c, 0x46, 0x3b}};
extern "C" HRESULT WINAPI SHCreateItemFromParsingName(PCWSTR pszPath, IBindCtx* pbc,
                                                      REFIID riid, void** ppv);

struct ThumbData {
    int width = 0, height = 0;
    std::vector<BYTE> bgra; // top-down 32bpp premultiplied alpha
};

static std::thread g_worker;
static std::mutex g_mtx;
static std::condition_variable g_cv;
static std::deque<std::wstring> g_queue;
static std::unordered_set<std::wstring> g_queued;
static std::unordered_set<std::wstring> g_invalidated; // 占位文件已被替换，丢弃其旧缩略图
static std::unordered_map<std::wstring, std::shared_ptr<ThumbData>> g_ready;
static std::unordered_map<std::wstring, std::shared_ptr<ThumbData>> g_cache; // UI 线程读取
static bool g_stop = true;

static std::shared_ptr<ThumbData> RenderThumbnail(const std::wstring& path, int size) {
    IShellItemImageFactory* factory = nullptr;
    HRESULT hr = SHCreateItemFromParsingName(path.c_str(), nullptr,
                                             kIID_IShellItemImageFactory,
                                             reinterpret_cast<void**>(&factory));
    if (FAILED(hr) || !factory) return nullptr;

    HBITMAP hbmp = nullptr;
    SIZE sz{size, size};
    // SIIGBF_RESIZETOFIT(0) | SIIGBF_BIGGERSIZEOK(0x1) | SIIGBF_THUMBNAILONLY(0x8)
    // 仅取真实内容缩略图，不取文件关联图标；失败时由调用方回退到 SHIL_JUMBO 图标
    hr = factory->GetImage(sz, 0x00000009, &hbmp);
    factory->Release();
    if (FAILED(hr) || !hbmp) return nullptr;

    BITMAP bm{};
    if (!GetObjectW(hbmp, sizeof(bm), &bm) || bm.bmWidth <= 0 || bm.bmHeight == 0 ||
        bm.bmWidth > 512 || std::abs(bm.bmHeight) > 512) {
        DeleteObject(hbmp);
        return nullptr;
    }
    int w = bm.bmWidth, h = std::abs(bm.bmHeight);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h; // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    auto result = std::make_shared<ThumbData>();
    result->width = w;
    result->height = h;
    result->bgra.resize(static_cast<size_t>(w) * h * 4);
    HDC dc = GetDC(nullptr);
    int ok = dc ? GetDIBits(dc, hbmp, 0, h, result->bgra.data(), &bi, DIB_RGB_COLORS) : 0;
    if (dc) ReleaseDC(nullptr, dc);
    DeleteObject(hbmp);
    if (!ok) return nullptr;

    // Shell 返回预乘 alpha；照片类缩略图往往完全没有 alpha 通道，补成不透明
    bool hasAlpha = false;
    for (size_t i = 3; i < result->bgra.size(); i += 4) {
        if (result->bgra[i] != 0) { hasAlpha = true; break; }
    }
    if (!hasAlpha) {
        for (size_t i = 3; i < result->bgra.size(); i += 4) result->bgra[i] = 255;
    }
    return result;
}

static void Worker() {
    OleInitialize(nullptr);
    for (;;) {
        std::wstring path;
        {
            std::unique_lock<std::mutex> lk(g_mtx);
            g_cv.wait(lk, [&] { return g_stop || !g_queue.empty(); });
            if (g_stop && g_queue.empty()) break;
            path = std::move(g_queue.front());
            g_queue.pop_front();
            g_queued.erase(path);
        }
        auto data = RenderThumbnail(path, 256);
        DebugLog("ThumbRender ok=%d w=%d h=%d path=%s",
                 data ? 1 : 0, data ? data->width : 0, data ? data->height : 0,
                 WideToUtf8(path).c_str());
        if (data) {
            bool stale = false;
            {
                std::lock_guard<std::mutex> lk(g_mtx);
                stale = g_invalidated.count(path) != 0;
                if (!stale) g_ready[path] = std::move(data);
            }
            if (!stale && g_app.hwndMain)
                PostMessageW(g_app.hwndMain, WM_APP_THUMB_READY, 0, 0);
        }
    }
    OleUninitialize();
}

bool StartThumbnailLoader() {
    if (!g_stop) return true;
    {
        std::lock_guard<std::mutex> lk(g_mtx);
        g_stop = false;
        g_queue.clear();
        g_queued.clear();
        g_invalidated.clear();
        g_ready.clear();
    }
    try {
        g_worker = std::thread(Worker);
    } catch (...) {
        g_stop = true;
        return false;
    }
    return true;
}

void StopThumbnailLoader() {
    if (g_stop) return;
    {
        std::lock_guard<std::mutex> lk(g_mtx);
        g_stop = true;
        g_cv.notify_all();
    }
    if (g_worker.joinable()) g_worker.join();
    std::lock_guard<std::mutex> lk(g_mtx);
    g_queue.clear();
    g_queued.clear();
    g_invalidated.clear();
    g_ready.clear();
    g_cache.clear();
}

void RequestThumbnail(const std::wstring& raw) {
    std::wstring path = NormalizePath(raw);
    if (path.empty()) return;
    {
        std::lock_guard<std::mutex> lk(g_mtx);
        g_invalidated.erase(path);
        if (g_stop || g_cache.count(path) || g_queued.count(path)) return;
        g_queued.insert(path);
        g_queue.push_back(path);
    }
    g_cv.notify_one();
}

void InvalidateThumbnail(const std::wstring& raw) {
    std::wstring path = NormalizePath(raw);
    if (path.empty()) return;
    std::lock_guard<std::mutex> lk(g_mtx);
    g_cache.erase(path);
    g_ready.erase(path);
    g_invalidated.insert(path);
}

void RequestThumbnailsForAllItems() {
    for (const auto& item : g_app.items)
        if (!item.paths.empty()) RequestThumbnail(item.paths[0]);
}

bool TakeReadyThumbnails() {
    std::unordered_map<std::wstring, std::shared_ptr<ThumbData>> moved;
    {
        std::lock_guard<std::mutex> lk(g_mtx);
        moved.swap(g_ready);
    }
    if (moved.empty()) return false;
    for (auto& kv : moved) g_cache[kv.first] = std::move(kv.second);
    return true;
}

const void* GetThumbnailData(const std::wstring& raw, int& width, int& height) {
    width = height = 0;
    std::wstring path = NormalizePath(raw);
    auto it = g_cache.find(path);
    if (it == g_cache.end() || !it->second) return nullptr;
    width = it->second->width;
    height = it->second->height;
    return it->second->bgra.data();
}

void DrawThumbnailData(HDC dc, int x, int y, int size, const void* data, int width, int height) {
    if (!data || width <= 0 || height <= 0) return;
    Gdiplus::Bitmap bmp(width, height, width * 4, PixelFormat32bppPARGB,
                        const_cast<BYTE*>(static_cast<const BYTE*>(data)));
    if (bmp.GetLastStatus() != Gdiplus::Ok) return;
    Gdiplus::Graphics gr(dc);
    if (gr.GetLastStatus() != Gdiplus::Ok) return;
    gr.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
    gr.SetSmoothingMode(Gdiplus::SmoothingModeHighQuality);
    // 等比居中留白（contain），保持原始宽高比，不裁切、不拉伸
    float scale = std::min(static_cast<float>(size) / width, static_cast<float>(size) / height);
    int dw = std::max(1, static_cast<int>(width * scale + 0.5f));
    int dh = std::max(1, static_cast<int>(height * scale + 0.5f));
    gr.DrawImage(&bmp, x + (size - dw) / 2, y + (size - dh) / 2, dw, dh);
}

// 部分 exe/图标资源在 256px 画布里只画了很小一块，周围全是透明留白。
// 直接缩放会只剩一个小点：先取 alpha 非透明包围盒，占比过小时裁掉留白再放大填满。
void DrawIconCropped(HDC dc, int x, int y, int size, HICON icon) {
    if (!dc || !icon) return;
    auto fallback = [&] { DrawIconEx(dc, x, y, icon, size, size, 0, nullptr, DI_NORMAL); };
    ICONINFO ii{};
    if (!GetIconInfo(icon, &ii)) { fallback(); return; }
    HBITMAP color = ii.hbmColor;
    if (!color) {
        if (ii.hbmMask) DeleteObject(ii.hbmMask);
        fallback();
        return;
    }
    BITMAP bm{};
    if (!GetObjectW(color, sizeof(bm), &bm) || bm.bmWidth <= 0 || bm.bmHeight <= 0 ||
        bm.bmWidth > 512 || bm.bmHeight > 512) {
        if (ii.hbmMask) DeleteObject(ii.hbmMask);
        DeleteObject(color);
        fallback();
        return;
    }
    int w = bm.bmWidth, h = bm.bmHeight;
    std::vector<BYTE> px(static_cast<size_t>(w) * h * 4);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h; // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    HDC screen = GetDC(nullptr);
    int ok = screen ? GetDIBits(screen, color, 0, h, px.data(), &bi, DIB_RGB_COLORS) : 0;
    if (screen) ReleaseDC(nullptr, screen);
    if (ii.hbmMask) DeleteObject(ii.hbmMask);
    DeleteObject(color);
    if (!ok) { fallback(); return; }

    int minX = w, minY = h, maxX = -1, maxY = -1;
    for (int yy = 0; yy < h; ++yy) {
        const BYTE* row = px.data() + static_cast<size_t>(yy) * w * 4;
        for (int xx = 0; xx < w; ++xx) {
            if (row[xx * 4 + 3] > 8) {
                if (xx < minX) minX = xx;
                if (xx > maxX) maxX = xx;
                if (yy < minY) minY = yy;
                if (yy > maxY) maxY = yy;
            }
        }
    }
    int cw = maxX - minX + 1, ch = maxY - minY + 1;
    if (cw <= 0 || ch <= 0) { fallback(); return; }

    // 内容已占画布一半以上：直接高质量缩放到目标尺寸
    if (cw >= w / 2 && ch >= h / 2) {
        Gdiplus::Bitmap bmp(w, h, w * 4, PixelFormat32bppPARGB, px.data());
        Gdiplus::Graphics gr(dc);
        if (bmp.GetLastStatus() == Gdiplus::Ok && gr.GetLastStatus() == Gdiplus::Ok) {
            gr.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
            gr.DrawImage(&bmp, x, y, size, size);
            return;
        }
        fallback();
        return;
    }

    // 内容占比过小：裁剪留白（留 1px 边距）后保持比例居中放大填满
    int sx = std::max(0, minX - 1), sy = std::max(0, minY - 1);
    int ex = std::min(w - 1, maxX + 1), ey = std::min(h - 1, maxY + 1);
    int sw = ex - sx + 1, sh = ey - sy + 1;
    BYTE* sub = px.data() + static_cast<size_t>(sy) * w * 4 + sx * 4;
    Gdiplus::Bitmap bmp(sw, sh, w * 4, PixelFormat32bppPARGB, sub);
    Gdiplus::Graphics gr(dc);
    if (bmp.GetLastStatus() == Gdiplus::Ok && gr.GetLastStatus() == Gdiplus::Ok) {
        gr.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
        gr.SetSmoothingMode(Gdiplus::SmoothingModeHighQuality);
        float scale = std::min(static_cast<float>(size) / sw, static_cast<float>(size) / sh);
        int dw = std::max(1, static_cast<int>(sw * scale));
        int dh = std::max(1, static_cast<int>(sh * scale));
        gr.DrawImage(&bmp, x + (size - dw) / 2, y + (size - dh) / 2, dw, dh);
        return;
    }
    fallback();
}

} // namespace fdrag
