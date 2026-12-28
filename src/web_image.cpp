#include "web_image.h"
#include <winhttp.h>
#include <gdiplus.h>
#include <algorithm>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <thread>
#include <unordered_set>
#include <cctype>
#include <cwctype>

namespace fdrag {

using std::wstring;
using std::string;
using std::vector;

// ==================== 常量与剪贴板格式 ====================

static constexpr size_t kMaxHtmlBytes = 1024 * 1024;
static constexpr size_t kMaxImageBytes = 20 * 1024 * 1024;
static constexpr size_t kMaxUrls = 16;
static constexpr size_t kMaxTextLen = 65536;
static constexpr int kMaxBitmapDim = 8192;

static CLIPFORMAT CfHtmlFormat() {
    static CLIPFORMAT cf = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(L"HTML Format"));
    return cf;
}
static CLIPFORMAT CfTextHtml() {
    static CLIPFORMAT cf = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(L"text/html"));
    return cf;
}
static CLIPFORMAT CfUriList() {
    static CLIPFORMAT cf = static_cast<CLIPFORMAT>(RegisterClipboardFormatW(L"text/uri-list"));
    return cf;
}

static bool HasFormatTymed(IDataObject* obj, CLIPFORMAT cf, DWORD tymed) {
    if (!obj || cf == 0) return false;
    FORMATETC fe{cf, nullptr, DVASPECT_CONTENT, -1, tymed};
    return obj->QueryGetData(&fe) == S_OK;
}

bool HasWebImageFormat(IDataObject* obj) {
    return HasFormatTymed(obj, CfHtmlFormat(), TYMED_HGLOBAL) ||
           HasFormatTymed(obj, CfTextHtml(), TYMED_HGLOBAL) ||
           HasFormatTymed(obj, CfUriList(), TYMED_HGLOBAL) ||
           HasFormatTymed(obj, CF_DIBV5, TYMED_HGLOBAL) ||
           HasFormatTymed(obj, CF_DIB, TYMED_HGLOBAL) ||
           HasFormatTymed(obj, CF_BITMAP, TYMED_GDI);
}

// ==================== IDataObject 读取 ====================

static bool ReadGlobalBytes(IDataObject* obj, CLIPFORMAT cf, vector<BYTE>& out, size_t cap) {
    if (!obj || cf == 0) return false;
    FORMATETC fe{cf, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    STGMEDIUM stg{};
    if (FAILED(obj->GetData(&fe, &stg)) || !stg.hGlobal) {
        if (stg.pUnkForRelease) ReleaseStgMedium(&stg);
        return false;
    }
    BYTE* raw = static_cast<BYTE*>(GlobalLock(stg.hGlobal));
    if (!raw) {
        ReleaseStgMedium(&stg);
        return false;
    }
    SIZE_T n = std::min<SIZE_T>(GlobalSize(stg.hGlobal), cap);
    out.assign(raw, raw + n);
    GlobalUnlock(stg.hGlobal);
    ReleaseStgMedium(&stg);
    return !out.empty();
}

static bool ReadTextFormat(IDataObject* obj, CLIPFORMAT cf, wstring& out) {
    vector<BYTE> raw;
    if (!ReadGlobalBytes(obj, cf, raw, kMaxTextLen * sizeof(wchar_t))) return false;
    if (cf == CF_UNICODETEXT) {
        size_t chars = std::min(raw.size() / sizeof(wchar_t), kMaxTextLen);
        const wchar_t* p = reinterpret_cast<const wchar_t*>(raw.data());
        for (size_t i = 0; i < chars && p[i] != L'\0'; ++i) out.push_back(p[i]);
    } else if (cf == CF_TEXT) {
        int len = MultiByteToWideChar(CP_ACP, 0, reinterpret_cast<const char*>(raw.data()),
                                      static_cast<int>(std::min(raw.size(), kMaxTextLen)), nullptr, 0);
        if (len > 0) {
            out.resize(static_cast<size_t>(len));
            MultiByteToWideChar(CP_ACP, 0, reinterpret_cast<const char*>(raw.data()),
                                static_cast<int>(std::min(raw.size(), kMaxTextLen)), &out[0], len);
        }
    } else {
        vector<char> bytes(raw.begin(), raw.end());
        bytes.push_back('\0');
        out = Utf8ToWide(bytes.data());
    }
    return !out.empty();
}

// ==================== 字符串与 URL 解析 ====================

static wstring Trim(const wstring& s) {
    size_t b = 0, e = s.size();
    while (b < e && iswspace(s[b])) ++b;
    while (e > b && iswspace(s[e - 1])) --e;
    return s.substr(b, e - b);
}

static bool StartsWithNoCase(const wstring& s, const wchar_t* prefix) {
    size_t n = wcslen(prefix);
    if (s.size() < n) return false;
    for (size_t i = 0; i < n; ++i)
        if (towlower(s[i]) != towlower(prefix[i])) return false;
    return true;
}

static size_t FindNoCase(const wstring& s, const wchar_t* needle, size_t from) {
    size_t n = wcslen(needle);
    if (from > s.size() || n > s.size() - from) return wstring::npos;
    for (size_t i = from; i <= s.size() - n; ++i) {
        bool ok = true;
        for (size_t j = 0; j < n; ++j) {
            if (towlower(s[i + j]) != towlower(needle[j])) { ok = false; break; }
        }
        if (ok) return i;
    }
    return wstring::npos;
}

static wstring HtmlEntityDecode(const wstring& s) {
    wstring out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] != L'&') { out.push_back(s[i]); continue; }
        size_t semi = s.find(L';', i + 1);
        if (semi == wstring::npos || semi - i > 12) { out.push_back(s[i]); continue; }
        wstring ent = s.substr(i + 1, semi - i - 1);
        wchar_t ch = 0;
        if (ent == L"amp") ch = L'&';
        else if (ent == L"quot") ch = L'"';
        else if (ent == L"apos" || ent == L"#39") ch = L'\'';
        else if (ent == L"lt") ch = L'<';
        else if (ent == L"gt") ch = L'>';
        else if (ent.size() >= 2 && ent[0] == L'#') {
            bool hex = (ent[1] == L'x' || ent[1] == L'X');
            const wchar_t* digits = ent.c_str() + (hex ? 2 : 1);
            wchar_t* end = nullptr;
            unsigned long cp = wcstoul(digits, &end, hex ? 16 : 10);
            if (end && *end == L'\0' && cp > 0 && cp <= 0x10FFFF) ch = static_cast<wchar_t>(cp);
        }
        if (ch) { out.push_back(ch); i = semi; }
        else out.push_back(s[i]);
    }
    return out;
}

static bool IsHttpUrl(const wstring& u) {
    return StartsWithNoCase(u, L"http://") || StartsWithNoCase(u, L"https://");
}

static bool IsDataImageUrl(const wstring& u) {
    return StartsWithNoCase(u, L"data:image/");
}

static bool HasImageExtension(const wstring& u) {
    // 去掉 query / fragment 后检查扩展名
    size_t cut = u.find_first_of(L"?#");
    wstring path = (cut == wstring::npos) ? u : u.substr(0, cut);
    static const wchar_t* exts[] = {
        L".png", L".jpg", L".jpeg", L".gif", L".webp", L".bmp",
        L".tif", L".tiff", L".ico", L".avif", L".jfif"
    };
    wstring lower = path;
    for (wchar_t& c : lower) c = towlower(c);
    for (const wchar_t* e : exts)
        if (lower.size() >= wcslen(e) &&
            lower.compare(lower.size() - wcslen(e), wcslen(e), e) == 0)
            return true;
    return false;
}

// <img> / uri-list 中显式标记为图片的地址（无扩展名 CDN 地址也接受）
static bool IsUsableImageUrl(const wstring& u) {
    return IsHttpUrl(u) || IsDataImageUrl(u);
}

// 纯文本中只有看起来就是图片直链才识别，避免误伤普通链接
static bool LooksLikeImageUrl(const wstring& u) {
    return IsDataImageUrl(u) || (IsHttpUrl(u) && HasImageExtension(u));
}

static void AddUniqueUrl(vector<wstring>& urls, const wstring& u) {
    if (urls.size() >= kMaxUrls) return;
    for (const auto& e : urls) if (e == u) return;
    urls.push_back(u);
}

// CF_HTML 含头部元信息，StartFragment/EndFragment 是 UTF-8 字节偏移，需先按字节截取再转宽字符
static string ExtractHtmlFragmentUtf8(const string& html) {
    long start = -1, end = -1, fragStart = -1, fragEnd = -1;
    size_t pos = 0;
    while (pos < html.size()) {
        size_t nl = html.find('\n', pos);
        string line = html.substr(pos, nl == string::npos ? string::npos : nl - pos);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t'))
            line.pop_back();
        if (line.empty()) {
            pos = (nl == string::npos) ? html.size() : nl + 1;
            break;
        }
        auto readOff = [&](const char* key) -> long {
            size_t k = strlen(key);
            if (line.size() > k && _strnicmp(line.c_str(), key, k) == 0)
                return atol(line.c_str() + k);
            return -1;
        };
        if (fragStart < 0) fragStart = readOff("StartFragment:");
        if (fragEnd < 0) fragEnd = readOff("EndFragment:");
        if (start < 0) start = readOff("StartHTML:");
        if (end < 0) end = readOff("EndHTML:");
        pos = (nl == string::npos) ? html.size() : nl + 1;
    }
    if (fragStart >= 0 && fragEnd > fragStart && static_cast<size_t>(fragEnd) <= html.size())
        return html.substr(static_cast<size_t>(fragStart), static_cast<size_t>(fragEnd - fragStart));
    if (start >= 0 && end > start && static_cast<size_t>(end) <= html.size())
        return html.substr(static_cast<size_t>(start), static_cast<size_t>(end - start));
    return html;
}

static void ExtractImgSrcs(const wstring& html, vector<wstring>& urls) {
    size_t pos = 0;
    while (pos < html.size()) {
        size_t tag = FindNoCase(html, L"<img", pos);
        if (tag == wstring::npos) break;
        size_t after = tag + 4;
        if (after < html.size() && !iswspace(html[after]) &&
            html[after] != L'>' && html[after] != L'/') {
            pos = after;
            continue;
        }
        size_t end = html.find(L'>', after);
        if (end == wstring::npos) break;
        wstring attrs = html.substr(after, end - after);
        size_t a = 0;
        while (a < attrs.size()) {
            size_t src = FindNoCase(attrs, L"src", a);
            if (src == wstring::npos) break;
            size_t afterSrc = src + 3;
            bool beforeOk = (src == 0 || iswspace(attrs[src - 1]) || attrs[src - 1] == L'/');
            bool afterOk = (afterSrc < attrs.size() &&
                            (iswspace(attrs[afterSrc]) || attrs[afterSrc] == L'='));
            if (beforeOk && afterOk) {
                size_t eq = attrs.find(L'=', afterSrc);
                if (eq != wstring::npos) {
                    size_t v = eq + 1;
                    while (v < attrs.size() && iswspace(attrs[v])) ++v;
                    wstring val;
                    if (v < attrs.size() && (attrs[v] == L'"' || attrs[v] == L'\'')) {
                        wchar_t q = attrs[v++];
                        size_t close = attrs.find(q, v);
                        val = attrs.substr(v, close == wstring::npos ? wstring::npos : close - v);
                    } else {
                        size_t e = v;
                        while (e < attrs.size() && !iswspace(attrs[e])) ++e;
                        val = attrs.substr(v, e - v);
                    }
                    val = Trim(HtmlEntityDecode(val));
                    if (IsUsableImageUrl(val)) AddUniqueUrl(urls, val);
                }
                break; // 每个 img 标签只取一个 src
            }
            a = src + 3;
        }
        pos = end + 1;
    }
}

static void AddLineUrls(const wstring& text, vector<wstring>& urls, bool strict) {
    size_t pos = 0;
    while (pos < text.size()) {
        size_t nl = text.find_first_of(L"\r\n", pos);
        wstring line = Trim(text.substr(pos, nl == wstring::npos ? wstring::npos : nl - pos));
        if (!line.empty() && line[0] != L'#') {
            wstring u = HtmlEntityDecode(line);
            if (strict ? LooksLikeImageUrl(u) : IsUsableImageUrl(u)) AddUniqueUrl(urls, u);
        }
        if (nl == wstring::npos) break;
        pos = nl + 1;
    }
}

static bool CollectUrls(IDataObject* obj, vector<wstring>& urls, wstring& fallback) {
    vector<BYTE> raw;
    if (ReadGlobalBytes(obj, CfHtmlFormat(), raw, kMaxHtmlBytes)) {
        string htmlBytes(raw.begin(), raw.end());
        ExtractImgSrcs(Utf8ToWide(ExtractHtmlFragmentUtf8(htmlBytes)), urls);
    }
    raw.clear();
    if (ReadGlobalBytes(obj, CfTextHtml(), raw, kMaxHtmlBytes)) {
        ExtractImgSrcs(Utf8ToWide(string(raw.begin(), raw.end())), urls);
    }
    raw.clear();
    if (ReadGlobalBytes(obj, CfUriList(), raw, kMaxHtmlBytes)) {
        AddLineUrls(Utf8ToWide(string(raw.begin(), raw.end())), urls, false);
    }
    wstring text;
    if (ReadTextFormat(obj, CF_UNICODETEXT, text) || ReadTextFormat(obj, CF_TEXT, text)) {
        AddLineUrls(text, urls, true);
    }
    if (urls.empty()) return false;
    // data: 内联图片没有可分享的 URL，失败时不降级为超长 base64 文本
    for (const auto& u : urls) {
        if (!IsDataImageUrl(u)) { fallback = u; break; }
    }
    return true;
}

// ==================== 位图捕获（CF_DIBV5 / CF_DIB / CF_BITMAP） ====================

static bool HbitmapToBgra(HBITMAP hbmp, vector<BYTE>& bgra, int& w, int& h) {
    if (!hbmp) return false;
    BITMAP bm{};
    if (!GetObjectW(hbmp, sizeof(bm), &bm) || bm.bmWidth <= 0 || bm.bmHeight == 0 ||
        bm.bmWidth > kMaxBitmapDim || bm.bmHeight > kMaxBitmapDim) return false;
    int width = bm.bmWidth, height = bm.bmHeight;
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = width;
    bi.bmiHeader.biHeight = -height; // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    vector<BYTE> px(static_cast<size_t>(width) * height * 4);
    HDC dc = GetDC(nullptr);
    if (!dc) return false;
    int ok = GetDIBits(dc, hbmp, 0, height, px.data(), &bi, DIB_RGB_COLORS);
    ReleaseDC(nullptr, dc);
    if (!ok) return false;

    // 32bpp DIB 的 alpha 常为脏数据：无半透明像素或大量 RGB>A 时统一补齐为不透明
    size_t nonTransparent = 0, badAlpha = 0;
    bool hasSemiAlpha = false;
    for (size_t i = 0; i < px.size(); i += 4) {
        BYTE a = px[i + 3];
        if (a != 0 && a != 255) hasSemiAlpha = true;
        if (a != 0) {
            ++nonTransparent;
            if (px[i] > a || px[i + 1] > a || px[i + 2] > a) ++badAlpha;
        }
    }
    if (!hasSemiAlpha || (nonTransparent > 0 && badAlpha * 2 > nonTransparent)) {
        for (size_t i = 3; i < px.size(); i += 4) px[i] = 255;
    }
    bgra = std::move(px);
    w = width;
    h = height;
    return true;
}

static bool DibToBgra(const BYTE* dib, size_t size, vector<BYTE>& bgra, int& w, int& h) {
    if (!dib || size < sizeof(BITMAPINFOHEADER)) return false;
    const BITMAPINFOHEADER* bh = reinterpret_cast<const BITMAPINFOHEADER*>(dib);
    if (bh->biSize < sizeof(BITMAPINFOHEADER) || bh->biWidth <= 0 || bh->biHeight == 0 ||
        bh->biWidth > kMaxBitmapDim || std::abs(bh->biHeight) > kMaxBitmapDim) return false;
    size_t off = bh->biSize;
    DWORD bpp = bh->biBitCount;
    if (bpp <= 8) off += (bh->biClrUsed ? bh->biClrUsed : (1u << bpp)) * sizeof(RGBQUAD);
    else if (bh->biCompression == BI_BITFIELDS && bh->biSize == sizeof(BITMAPINFOHEADER)) off += 12;
    if (off > size) return false;

    HDC dc = GetDC(nullptr);
    if (!dc) return false;
    HBITMAP hbmp = CreateDIBitmap(dc, bh, CBM_INIT, dib + off,
                                  reinterpret_cast<const BITMAPINFO*>(dib), DIB_RGB_COLORS);
    bool ok = HbitmapToBgra(hbmp, bgra, w, h);
    if (hbmp) DeleteObject(hbmp);
    ReleaseDC(nullptr, dc);
    return ok;
}

static void CaptureBitmap(IDataObject* obj, vector<BYTE>& bgra, int& w, int& h) {
    vector<BYTE> raw;
    for (CLIPFORMAT cf : {CF_DIBV5, CF_DIB}) {
        raw.clear();
        if (ReadGlobalBytes(obj, cf, raw, kMaxImageBytes) &&
            DibToBgra(raw.data(), raw.size(), bgra, w, h))
            return;
    }
    FORMATETC fe{CF_BITMAP, nullptr, DVASPECT_CONTENT, -1, TYMED_GDI};
    STGMEDIUM stg{};
    if (SUCCEEDED(obj->GetData(&fe, &stg)) && stg.hBitmap) {
        HbitmapToBgra(stg.hBitmap, bgra, w, h);
    }
    if (stg.pUnkForRelease || stg.hBitmap) ReleaseStgMedium(&stg);
}

// ==================== 编码、下载与落盘 ====================

static bool GetPngEncoderClsid(CLSID* clsid) {
    UINT count = 0, size = 0;
    if (Gdiplus::GetImageEncodersSize(&count, &size) != Gdiplus::Ok || count == 0) return false;
    vector<BYTE> buf(size);
    auto* infos = reinterpret_cast<Gdiplus::ImageCodecInfo*>(buf.data());
    if (Gdiplus::GetImageEncoders(count, size, infos) != Gdiplus::Ok) return false;
    for (UINT i = 0; i < count; ++i) {
        if (wcscmp(infos[i].MimeType, L"image/png") == 0) {
            *clsid = infos[i].Clsid;
            return true;
        }
    }
    return false;
}

static bool SaveBgraAsPng(const wstring& path, const vector<BYTE>& bgra, int w, int h) {
    CLSID clsid{};
    if (!GetPngEncoderClsid(&clsid)) return false;
    Gdiplus::Bitmap bmp(w, h, w * 4, PixelFormat32bppARGB,
                        const_cast<BYTE*>(bgra.data()));
    if (bmp.GetLastStatus() != Gdiplus::Ok) return false;
    return bmp.Save(path.c_str(), &clsid) == Gdiplus::Ok;
}

static const wchar_t* ExtFromMagic(const vector<BYTE>& d) {
    if (d.size() >= 8 && memcmp(d.data(), "\x89PNG\r\n\x1a\n", 8) == 0) return L".png";
    if (d.size() >= 3 && d[0] == 0xFF && d[1] == 0xD8 && d[2] == 0xFF) return L".jpg";
    if (d.size() >= 6 && (memcmp(d.data(), "GIF87a", 6) == 0 ||
                          memcmp(d.data(), "GIF89a", 6) == 0)) return L".gif";
    if (d.size() >= 12 && memcmp(d.data(), "RIFF", 4) == 0 &&
        memcmp(d.data() + 8, "WEBP", 4) == 0) return L".webp";
    if (d.size() >= 2 && d[0] == 'B' && d[1] == 'M') return L".bmp";
    if (d.size() >= 4 && (memcmp(d.data(), "II*\0", 4) == 0 ||
                          memcmp(d.data(), "MM\0*", 4) == 0)) return L".tif";
    if (d.size() >= 4 && d[0] == 0 && d[1] == 0 && d[2] == 1 && d[3] == 0) return L".ico";
    if (d.size() >= 12 && memcmp(d.data() + 4, "ftyp", 4) == 0 &&
        (memcmp(d.data() + 8, "avif", 4) == 0 || memcmp(d.data() + 8, "avis", 4) == 0))
        return L".avif";
    return nullptr;
}

static const wchar_t* ExtFromContentType(const wstring& ct) {
    wstring lower = ct;
    for (wchar_t& c : lower) c = towlower(c);
    if (lower.find(L"image/jpeg") != wstring::npos || lower.find(L"image/jpg") != wstring::npos) return L".jpg";
    if (lower.find(L"image/png") != wstring::npos) return L".png";
    if (lower.find(L"image/gif") != wstring::npos) return L".gif";
    if (lower.find(L"image/webp") != wstring::npos) return L".webp";
    if (lower.find(L"image/bmp") != wstring::npos) return L".bmp";
    if (lower.find(L"image/tiff") != wstring::npos) return L".tif";
    if (lower.find(L"image/x-icon") != wstring::npos || lower.find(L"image/vnd.microsoft.icon") != wstring::npos) return L".ico";
    if (lower.find(L"image/avif") != wstring::npos) return L".avif";
    return nullptr;
}

static string UrlDecodeUtf8(const string& s) {
    string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size() && isxdigit(static_cast<unsigned char>(s[i + 1])) &&
            isxdigit(static_cast<unsigned char>(s[i + 2]))) {
            auto hex = [](char c) -> int {
                return (c >= '0' && c <= '9') ? c - '0'
                     : (c >= 'a' && c <= 'f') ? c - 'a' + 10 : c - 'A' + 10;
            };
            out.push_back(static_cast<char>((hex(s[i + 1]) << 4) | hex(s[i + 2])));
            i += 2;
        } else if (s[i] == '+') {
            out.push_back(' ');
        } else {
            out.push_back(s[i]);
        }
    }
    return out;
}

static bool Base64Decode(const string& in, vector<BYTE>& out) {
    static const char table[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    auto val = [](char c) -> int {
        if (c >= 'A' && c <= 'Z') return c - 'A';
        if (c >= 'a' && c <= 'z') return c - 'a' + 26;
        if (c >= '0' && c <= '9') return c - '0' + 52;
        if (c == '+') return 62;
        if (c == '/') return 63;
        return -1;
    };
    int quad[4], n = 0;
    out.clear();
    for (unsigned char c : in) {
        if (isspace(c) || c == '=') continue;
        int v = val(static_cast<char>(c));
        if (v < 0) return false;
        quad[n++] = v;
        if (n == 4) {
            out.push_back(static_cast<BYTE>((quad[0] << 2) | (quad[1] >> 4)));
            out.push_back(static_cast<BYTE>(((quad[1] & 0x0F) << 4) | (quad[2] >> 2)));
            out.push_back(static_cast<BYTE>(((quad[2] & 0x03) << 6) | quad[3]));
            n = 0;
        }
        if (out.size() > kMaxImageBytes) return false;
    }
    if (n == 2) out.push_back(static_cast<BYTE>((quad[0] << 2) | (quad[1] >> 4)));
    else if (n == 3) {
        out.push_back(static_cast<BYTE>((quad[0] << 2) | (quad[1] >> 4)));
        out.push_back(static_cast<BYTE>(((quad[1] & 0x0F) << 4) | (quad[2] >> 2)));
    } else if (n == 1) return false;
    return !out.empty();
}

static bool DecodeDataImage(const wstring& url, vector<BYTE>& out, wstring& mime) {
    size_t comma = url.find(L',');
    if (comma == wstring::npos) return false;
    wstring header = url.substr(5, comma - 5); // 跳过 "data:"
    size_t semi = header.find(L';');
    mime = (semi == wstring::npos) ? header : header.substr(0, semi);
    if (!StartsWithNoCase(mime, L"image/")) return false;
    string payload = WideToUtf8(url.substr(comma + 1));
    if (payload.size() > kMaxImageBytes * 2) return false;
    if (FindNoCase(header, L"base64", 0) != wstring::npos)
        return Base64Decode(payload, out);
    out.assign(payload.begin(), payload.end());
    return !out.empty();
}

static bool HttpDownloadImage(const wstring& url, vector<BYTE>& out, wstring& contentType) {
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256]{}, path[4096]{}, extra[2048]{};
    uc.lpszHostName = host; uc.dwHostNameLength = ARRAYSIZE(host);
    uc.lpszUrlPath = path; uc.dwUrlPathLength = ARRAYSIZE(path);
    uc.lpszExtraInfo = extra; uc.dwExtraInfoLength = ARRAYSIZE(extra);
    if (!WinHttpCrackUrl(url.c_str(), 0, ICU_ESCAPE, &uc)) {
        DebugLog("WebImage CrackUrl failed err=%u", GetLastError());
        return false;
    }
    if (uc.nScheme != INTERNET_SCHEME_HTTPS && uc.nScheme != INTERNET_SCHEME_HTTP) return false;

    HINTERNET session = WinHttpOpen(L"YoinkForWindows/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) return false;
    WinHttpSetTimeouts(session, 8000, 8000, 10000, 15000);
    DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    WinHttpSetOption(session, WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy));

    HINTERNET connect = WinHttpConnect(session, host, uc.nPort, 0);
    HINTERNET request = nullptr;
    bool ok = false;
    wstring reqPath = path;
    if (reqPath.find(L'?') == wstring::npos && extra[0] == L'?') reqPath += extra;
    if (connect) {
        request = WinHttpOpenRequest(connect, L"GET", reqPath.c_str(), nullptr, nullptr,
                                     WINHTTP_DEFAULT_ACCEPT_TYPES,
                                     uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
    }
    if (request) {
        static const wchar_t* headers =
            L"User-Agent: YoinkForWindows/1.0\r\nAccept: image/avif,image/webp,image/*,*/*;q=0.8\r\n";
        if (WinHttpSendRequest(request, headers, static_cast<DWORD>(-1),
                               WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
            WinHttpReceiveResponse(request, nullptr)) {
            DWORD status = 0, statusLen = sizeof(status);
            if (WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                    WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusLen,
                                    WINHTTP_NO_HEADER_INDEX) && status == 200) {
                wchar_t ct[256]{};
                DWORD ctLen = sizeof(ct);
                if (WinHttpQueryHeaders(request, WINHTTP_QUERY_CONTENT_TYPE,
                                        WINHTTP_HEADER_NAME_BY_INDEX, ct, &ctLen,
                                        WINHTTP_NO_HEADER_INDEX))
                    contentType = ct;
                ok = true;
                out.clear();
                char buf[16384];
                while (ok) {
                    DWORD avail = 0;
                    if (!WinHttpQueryDataAvailable(request, &avail)) { ok = false; break; }
                    if (avail == 0) break;
                    while (avail > 0) {
                        DWORD want = std::min<DWORD>(avail, sizeof(buf));
                        DWORD got = 0;
                        if (!WinHttpReadData(request, buf, want, &got) || got == 0) { ok = false; break; }
                        avail -= got;
                        if (out.size() + got > kMaxImageBytes) { ok = false; break; }
                        out.insert(out.end(), buf, buf + got);
                    }
                }
            } else {
                DebugLog("WebImage HTTP status=%u", status);
            }
        }
    }
    if (request) WinHttpCloseHandle(request);
    if (connect) WinHttpCloseHandle(connect);
    WinHttpCloseHandle(session);
    return ok && !out.empty();
}

static wstring SafeFileNameFromUrl(const wstring& url) {
    size_t cut = url.find_first_of(L"?#");
    wstring path = (cut == wstring::npos) ? url : url.substr(0, cut);
    size_t slash = path.find_last_of(L"/\\");
    wstring name = (slash == wstring::npos) ? path : path.substr(slash + 1);
    string decoded = UrlDecodeUtf8(WideToUtf8(name));
    wstring wide = Utf8ToWide(decoded);
    wstring clean;
    for (wchar_t c : wide) {
        if (c < 0x20 || wcschr(L"<>: \"/\\|?*", c)) clean.push_back(L'_');
        else clean.push_back(c);
        if (clean.size() >= 60) break;
    }
    while (!clean.empty() && (clean.back() == L'.' || clean.back() == L' ')) clean.pop_back();
    while (!clean.empty() && clean.front() == L'.') clean.erase(clean.begin());
    if (clean.empty()) clean = L"image";
    return clean;
}

static bool SaveImageFile(const vector<BYTE>& data, const wstring& url,
                          const wstring& contentType, vector<wstring>& paths) {
    const wchar_t* ext = ExtFromMagic(data);
    if (!ext) ext = ExtFromContentType(contentType);
    if (!ext) {
        wstring lower = url;
        for (wchar_t& c : lower) c = towlower(c);
        for (const wchar_t* candidate : {L".png", L".jpg", L".jpeg", L".gif", L".webp", L".bmp", L".avif"})
            if (lower.find(candidate) != wstring::npos) {
                ext = wcscmp(candidate, L".jpeg") == 0 ? L".jpg" : candidate;
                break;
            }
    }
    if (!ext) {
        DebugLog("WebImage unknown image format url=%s", WideToUtf8(url).c_str());
        return false;
    }

    wstring dir = GetDataDir() + L"\\Images"; // 与 settings.json / YoinkForWindows.json 同级的 Images 文件夹
    CreateDirectoryW(dir.c_str(), nullptr);
    wstring fileBase = IsDataImageUrl(url) ? (L"image_" + std::to_wstring(GetTickCount64()))
                                           : SafeFileNameFromUrl(url);
    // 去掉原文件名自带的图片扩展名，避免 sample.png.png 这类重复后缀
    static const wchar_t* knownExts[] = {
        L".png", L".jpg", L".jpeg", L".gif", L".webp", L".bmp",
        L".tif", L".tiff", L".ico", L".avif", L".jfif"
    };
    wstring lowerBase = fileBase;
    for (wchar_t& c : lowerBase) c = towlower(c);
    for (const wchar_t* e : knownExts) {
        size_t n = wcslen(e);
        if (lowerBase.size() > n && lowerBase.compare(lowerBase.size() - n, n, e) == 0) {
            fileBase.resize(fileBase.size() - n);
            break;
        }
    }
    wstring base = dir + L"\\" + fileBase;
    wstring path = base + ext;
    for (int i = 2; i < 1000 && PathExists(path); ++i)
        path = base + L"_" + std::to_wstring(i) + ext;
    if (PathExists(path)) {
        wchar_t stamp[32];
        swprintf_s(stamp, L"_%llu", GetTickCount64());
        path = base + stamp + ext;
    }

    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
                           CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        DebugLog("WebImage CreateFile failed err=%u", GetLastError());
        return false;
    }
    DWORD written = 0;
    bool ok = WriteFile(h, data.data(), static_cast<DWORD>(data.size()), &written, nullptr) &&
              written == data.size();
    CloseHandle(h);
    if (!ok) {
        DeleteFileW(path.c_str());
        return false;
    }
    paths.push_back(path);
    return true;
}

// ==================== 即时占位图（下载中） ====================

static bool MakePlaceholderPng(vector<BYTE>& out) {
    static vector<BYTE> cached;
    if (!cached.empty()) { out = cached; return true; }
    const int W = 192, H = 192;
    Gdiplus::Bitmap bmp(W, H, PixelFormat32bppARGB);
    Gdiplus::Graphics gr(&bmp);
    gr.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    gr.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAlias);
    Gdiplus::SolidBrush bg(Gdiplus::Color(245, 247, 250));
    gr.FillRectangle(&bg, 0, 0, W, H);
    Gdiplus::Pen ring(Gdiplus::Color(60, 130, 230), 6.0f);
    gr.DrawArc(&ring, W / 2 - 26, H / 2 - 42, 52, 52, 0, 280);
    Gdiplus::FontFamily fam(L"Microsoft YaHei");
    Gdiplus::Font font(&fam, 14.0f, Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
    Gdiplus::SolidBrush fg(Gdiplus::Color(90, 105, 125));
    Gdiplus::StringFormat sf;
    sf.SetAlignment(Gdiplus::StringAlignmentCenter);
    sf.SetLineAlignment(Gdiplus::StringAlignmentCenter);
    gr.DrawString(L"下载中…", -1, &font, Gdiplus::RectF(0, H / 2 + 6, W, 30), &sf, &fg);

    CLSID clsid{};
    if (!GetPngEncoderClsid(&clsid)) return false;
    IStream* stream = nullptr;
    if (CreateStreamOnHGlobal(nullptr, TRUE, &stream) != S_OK) return false;
    bool ok = bmp.Save(stream, &clsid) == Gdiplus::Ok;
    if (ok) {
        STATSTG st{};
        if (stream->Stat(&st, STATFLAG_NONAME) == S_OK && st.cbSize.QuadPart > 0) {
            ULONG size = static_cast<ULONG>(st.cbSize.QuadPart);
            cached.resize(size);
            LARGE_INTEGER zero{};
            stream->Seek(zero, STREAM_SEEK_SET, nullptr);
            ULONG read = 0;
            ok = stream->Read(cached.data(), size, &read) == S_OK && read == size;
        } else ok = false;
    }
    stream->Release();
    if (!ok) cached.clear();
    else out = cached;
    return ok;
}

static wstring CreatePlaceholderFile() {
    static ULONGLONG seq = 0;
    vector<BYTE> png;
    if (!MakePlaceholderPng(png)) return {};
    wstring dir = GetDataDir() + L"\\Images";
    CreateDirectoryW(dir.c_str(), nullptr);
    wchar_t name[128]{};
    for (int attempt = 0; attempt < 100; ++attempt) {
        swprintf_s(name, L"pending_%llu_%llu.png", GetTickCount64(), ++seq);
        wstring path = dir + L"\\" + name;
        HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr,
                               CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) continue;
        DWORD written = 0;
        bool ok = WriteFile(h, png.data(), static_cast<DWORD>(png.size()), &written, nullptr) &&
                  written == png.size();
        CloseHandle(h);
        if (ok) return path;
        DeleteFileW(path.c_str());
    }
    return {};
}

static wstring FileNameOf(const wstring& path) {
    size_t slash = path.find_last_of(L"\\/");
    return slash == wstring::npos ? path : path.substr(slash + 1);
}

// ==================== 后台任务队列 ====================

struct WebImageJob {
    vector<wstring> urls;
    vector<wstring> placeholders; // 与 urls 一一对应的占位文件（已加入暂存区）
    vector<BYTE> bgra; // 位图兜底（top-down 32bpp BGRA）
    int bmpW = 0, bmpH = 0;
    wstring fallbackText;
};

static std::thread g_worker;
static std::mutex g_mtx;
static std::condition_variable g_cv;
static std::deque<WebImageJob> g_queue;
static bool g_stop = false;

static void Worker() {
    for (;;) {
        WebImageJob job;
        {
            std::unique_lock<std::mutex> lk(g_mtx);
            g_cv.wait(lk, [&] { return g_stop || !g_queue.empty(); });
            if (g_stop && g_queue.empty()) break;
            job = std::move(g_queue.front());
            g_queue.pop_front();
        }
        auto* result = new WebImageResult();
        result->fallbackText = job.fallbackText;

        for (size_t i = 0; i < job.urls.size(); ++i) {
            const wstring& url = job.urls[i];
            vector<BYTE> data;
            wstring mime;
            bool ok = IsDataImageUrl(url) ? DecodeDataImage(url, data, mime)
                                          : HttpDownloadImage(url, data, mime);
            wstring realPath;
            if (ok) {
                vector<wstring> saved;
                if (SaveImageFile(data, url, mime, saved) && !saved.empty()) realPath = saved[0];
            }
            DebugLog("WebImageFetch ok=%d bytes=%zu url=%s",
                     ok ? 1 : 0, data.size(), WideToUtf8(url).c_str());
            if (i < job.placeholders.size()) {
                result->replacements.push_back({job.placeholders[i], realPath});
            } else if (!realPath.empty()) {
                result->paths.push_back(realPath);
            }
            if (result->replacements.size() + result->paths.size() >= kMaxUrls) break;
        }
        // URL 全部失败或不存在时，用剪贴板位图兜底替换第一个占位条目
        bool anyOk = false;
        for (const auto& r : result->replacements)
            if (!r.realPath.empty()) { anyOk = true; break; }
        if (!anyOk && result->paths.empty() && !job.bgra.empty() && job.bmpW > 0 && job.bmpH > 0) {
            wstring dir = GetDataDir() + L"\\Images";
            CreateDirectoryW(dir.c_str(), nullptr);
            wchar_t stamp[32];
            swprintf_s(stamp, L"image_%llu.png", GetTickCount64());
            wstring path = dir + L"\\" + stamp;
            for (int i = 2; i < 1000 && PathExists(path); ++i) {
                swprintf_s(stamp, L"image_%llu_%d.png", GetTickCount64(), i);
                path = dir + L"\\" + stamp;
            }
            if (SaveBgraAsPng(path, job.bgra, job.bmpW, job.bmpH)) {
                if (!result->replacements.empty()) result->replacements[0].realPath = path;
                else result->paths.push_back(path);
                DebugLog("WebImageBitmapSaved %dx%d", job.bmpW, job.bmpH);
            }
        }

        if (g_app.hwndHost && IsWindow(g_app.hwndHost)) {
            if (!PostMessageW(g_app.hwndHost, WM_APP_WEB_IMAGE_READY, 0,
                              reinterpret_cast<LPARAM>(result)))
                delete result;
        } else {
            delete result;
        }
    }
}

static void Enqueue(WebImageJob job) {
    {
        std::lock_guard<std::mutex> lk(g_mtx);
        if (g_stop) return;
        g_queue.push_back(std::move(job));
        if (!g_worker.joinable()) g_worker = std::thread(Worker);
    }
    g_cv.notify_one();
}

bool HandleWebImageDrop(IDataObject* obj) {
    if (!obj) return false;
    WebImageJob job;
    if (!CollectUrls(obj, job.urls, job.fallbackText)) return false;
    // 位图快照同步抓取（必须在 STGMEDIUM 释放前完成），仅在 URL 下载全部失败时使用
    CaptureBitmap(obj, job.bgra, job.bmpW, job.bmpH);
    // 立即创建占位文件并加入暂存区，松手即见卡片；网络下载在后台进行
    for (size_t i = 0; i < job.urls.size() && job.placeholders.size() < kMaxUrls; ++i) {
        wstring ph = CreatePlaceholderFile();
        if (ph.empty()) break;
        job.placeholders.push_back(ph);
    }
    if (!job.placeholders.empty()) ShelfAddPaths(job.placeholders);
    DebugLog("WebImageDrop urls=%zu placeholders=%zu bitmap=%d fallback=%s",
             job.urls.size(), job.placeholders.size(), job.bmpW > 0 ? 1 : 0,
             WideToUtf8(job.fallbackText).c_str());
    Enqueue(std::move(job));
    return true;
}

void OnWebImageResult(WebImageResult* result) {
    if (!result) return;
    if (!result->replacements.empty()) {
        bool changed = false, anySuccess = false;
        for (const auto& rep : result->replacements) {
            wstring ph = NormalizePath(rep.placeholder);
            wstring real = rep.realPath.empty() ? wstring() : NormalizePath(rep.realPath);
            if (!real.empty()) anySuccess = true;
            for (auto& item : g_app.items) {
                for (size_t i = 0; i < item.paths.size(); ++i) {
                    if (NormalizePath(item.paths[i]) != ph) continue;
                    if (!real.empty()) {
                        item.paths[i] = real;
                        if (item.paths.size() == 1) item.displayName = FileNameOf(real);
                    } else {
                        item.paths.erase(item.paths.begin() + i);
                    }
                    changed = true;
                    break;
                }
            }
            InvalidateThumbnail(ph);
            if (!real.empty()) RequestThumbnail(real);
            DeleteFileW(rep.placeholder.c_str());
        }
        g_app.items.erase(
            std::remove_if(g_app.items.begin(), g_app.items.end(),
                           [](const ShelfItem& it) { return it.paths.empty(); }),
            g_app.items.end());
        if (changed) { RefreshShelf(); SaveItems(); }
        DebugLog("WebImageReplace total=%zu success=%d",
                 result->replacements.size(), anySuccess ? 1 : 0);
        if (!anySuccess && !result->fallbackText.empty()) ShelfAddText(result->fallbackText);
    } else {
        if (!result->paths.empty()) ShelfAddPaths(result->paths);
        else if (!result->fallbackText.empty()) ShelfAddText(result->fallbackText);
    }
    if (g_app.hwndSettings && IsWindow(g_app.hwndSettings))
        PostMessageW(g_app.hwndSettings, WM_APP_CACHE_REFRESH, 0, 0);
    delete result;
}

void CleanupPendingPlaceholders() {
    wstring dir = GetDataDir() + L"\\Images";
    WIN32_FIND_DATAW fd{};
    HANDLE hFind = FindFirstFileW((dir + L"\\pending_*.png").c_str(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) return;
    std::unordered_set<wstring> pending;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
            pending.insert(NormalizePath(dir + L"\\" + fd.cFileName));
    } while (FindNextFileW(hFind, &fd));
    FindClose(hFind);
    if (pending.empty()) return;
    bool changed = false;
    for (auto it = g_app.items.begin(); it != g_app.items.end();) {
        auto& paths = it->paths;
        size_t before = paths.size();
        paths.erase(std::remove_if(paths.begin(), paths.end(), [&](const wstring& p) {
            return pending.count(NormalizePath(p)) != 0;
        }), paths.end());
        if (paths.size() != before) changed = true;
        it = paths.empty() ? g_app.items.erase(it) : it + 1;
    }
    for (const auto& p : pending) DeleteFileW(p.c_str());
    if (changed) SaveItems();
    DebugLog("CleanupPendingPlaceholders files=%zu", pending.size());
}

// 递归遍历 Images 目录，收集文件（跳过 . 与 ..）
static void CollectCacheFiles(const wstring& dir, vector<wstring>& files,
                              std::unordered_set<wstring>& used, ImageCacheStats& st) {
    vector<wstring> stack{dir};
    while (!stack.empty()) {
        wstring cur = stack.back();
        stack.pop_back();
        WIN32_FIND_DATAW fd{};
        HANDLE hFind = FindFirstFileW((cur + L"\\*").c_str(), &fd);
        if (hFind == INVALID_HANDLE_VALUE) continue;
        do {
            const wchar_t* name = fd.cFileName;
            if (name[0] == L'.' && (name[1] == 0 || (name[1] == L'.' && name[2] == 0))) continue;
            wstring full = cur + L"\\" + name;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                stack.push_back(full);
                continue;
            }
            ULONGLONG sz = (static_cast<ULONGLONG>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
            st.totalBytes += sz;
            ++st.totalFiles;
            files.push_back(full);
            if (!used.count(NormalizePath(full))) {
                st.cleanableBytes += sz;
                ++st.cleanableFiles;
            }
        } while (FindNextFileW(hFind, &fd));
        FindClose(hFind);
    }
}

static void CollectUsedImagePaths(std::unordered_set<wstring>& used) {
    for (const auto& item : g_app.items) {
        if (item.kind != ShelfItemKind::File) continue;
        for (const auto& p : item.paths) used.insert(NormalizePath(p));
    }
}

ImageCacheStats GetImageCacheStats() {
    ImageCacheStats st;
    std::unordered_set<wstring> used;
    CollectUsedImagePaths(used);
    vector<wstring> files;
    CollectCacheFiles(GetDataDir() + L"\\Images", files, used, st);
    return st;
}

int ClearImageCache() {
    std::unordered_set<wstring> used;
    CollectUsedImagePaths(used);
    vector<wstring> files;
    ImageCacheStats st;
    CollectCacheFiles(GetDataDir() + L"\\Images", files, used, st);
    int deleted = 0;
    for (const auto& f : files) {
        if (used.count(NormalizePath(f))) continue;
        if (DeleteFileW(f.c_str())) {
            InvalidateThumbnail(f);
            ++deleted;
        }
    }
    DebugLog("ClearImageCache deleted=%d files=%d", deleted, st.totalFiles);
    return deleted;
}

void StopWebImageLoader() {
    {
        std::lock_guard<std::mutex> lk(g_mtx);
        g_stop = true;
    }
    g_cv.notify_all();
    if (g_worker.joinable()) g_worker.join();
}

} // namespace fdrag
