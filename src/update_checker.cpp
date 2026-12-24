#include "app.h"
#include "i18n.h"
#include "json.h"
#include <winhttp.h>
#include <atomic>
#include <ctime>
#include <algorithm>
#include <cstdlib>
#include <cstring>

namespace fdrag {

using std::wstring;
using std::string;

UpdateInfo g_updateInfo;
static std::atomic<bool> g_updateBusy{false};

static const wchar_t* kLatestReleaseApi =
    L"https://api.github.com/repos/andandroidor/yoink-for-windows/releases/latest";
static const wchar_t* kReleasesPage =
    L"https://github.com/andandroidor/yoink-for-windows/releases/latest";
static constexpr size_t kMaxApiBytes = 2 * 1024 * 1024;
static constexpr size_t kMaxExeBytes = 64 * 1024 * 1024;
static constexpr long long kCheckIntervalSec = 24 * 3600;

enum class CheckOutcome { UpToDate, Available, Failed };

static void PostResult(UpdateResult result, bool manual) {
    if (g_app.hwndHost && IsWindow(g_app.hwndHost))
        PostMessageW(g_app.hwndHost, WM_APP_UPDATE_RESULT,
                     static_cast<WPARAM>(result), manual ? 1 : 0);
    if (g_app.hwndSettings && IsWindow(g_app.hwndSettings))
        PostMessageW(g_app.hwndSettings, WM_APP_UPDATE_RESULT,
                     static_cast<WPARAM>(result), manual ? 1 : 0);
}

static void OpenReleasePage() {
    wstring url = g_updateInfo.releaseUrl.empty() ? kReleasesPage : g_updateInfo.releaseUrl;
    ShellExecuteW(nullptr, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

// ---- 语义化版本比较（v1.2.3 -> {1,2,3}） ----
static bool ParseVersionTriplet(const string& s, int out[3]) {
    size_t pos = 0;
    if (pos < s.size() && (s[pos] == 'v' || s[pos] == 'V')) ++pos;
    string core = s.substr(pos);
    pos = 0; // core 已去掉前缀，重新从 0 开始分段
    size_t cut = core.find_first_of("-+");
    if (cut != string::npos) core.resize(cut);
    if (core.empty()) return false;
    int vals[3] = {0, 0, 0};
    for (int i = 0; i < 3; ++i) {
        size_t dot = core.find('.', pos);
        string seg = (dot == string::npos) ? core.substr(pos) : core.substr(pos, dot - pos);
        if (seg.empty() || seg.size() > 9) return false;
        for (char c : seg) if (c < '0' || c > '9') return false;
        vals[i] = std::atoi(seg.c_str());
        if (dot == string::npos) break;
        pos = dot + 1;
    }
    out[0] = vals[0]; out[1] = vals[1]; out[2] = vals[2];
    return true;
}

static int CompareTriplet(const int a[3], const int b[3]) {
    for (int i = 0; i < 3; ++i) {
        if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
    }
    return 0;
}

// ---- WinHTTP 简单 GET（支持重定向，text 与 file 二选一或同时） ----
static bool HttpGet(const wstring& url, string* text, HANDLE file,
                    size_t maxBytes, const wchar_t* headers) {
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[256]{}, path[2048]{};
    uc.lpszHostName = host; uc.dwHostNameLength = ARRAYSIZE(host);
    uc.lpszUrlPath = path; uc.dwUrlPathLength = ARRAYSIZE(path);
    if (!WinHttpCrackUrl(url.c_str(), 0, ICU_ESCAPE, &uc)) {
        DebugLog("HttpGet CrackUrl failed err=%u", GetLastError());
        return false;
    }
    if (uc.nScheme != INTERNET_SCHEME_HTTPS && uc.nScheme != INTERNET_SCHEME_HTTP) return false;

    HINTERNET session = WinHttpOpen(L"YoinkForWindows/1.0", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) {
        DebugLog("HttpGet WinHttpOpen failed err=%u", GetLastError());
        return false;
    }
    WinHttpSetTimeouts(session, 10000, 10000, 15000, 30000);
    DWORD policy = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
    WinHttpSetOption(session, WINHTTP_OPTION_REDIRECT_POLICY, &policy, sizeof(policy));

    HINTERNET connect = WinHttpConnect(session, host, uc.nPort, 0);
    if (!connect) {
        DebugLog("HttpGet Connect failed err=%u host=%ls port=%u", GetLastError(), host, uc.nPort);
        WinHttpCloseHandle(session);
        return false;
    }
    HINTERNET request = WinHttpOpenRequest(connect, L"GET", path, nullptr, WINHTTP_NO_REFERER,
                                           WINHTTP_DEFAULT_ACCEPT_TYPES,
                                           uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
    bool ok = false;
    if (!request) {
        DebugLog("HttpGet OpenRequest failed err=%u", GetLastError());
    }
    if (request) {
            if (!WinHttpSendRequest(request, headers, headers ? static_cast<DWORD>(-1) : 0,
                                    WINHTTP_NO_REQUEST_DATA, 0, 0, 0)) {
                DebugLog("HttpGet SendRequest failed err=%u", GetLastError());
            } else if (!WinHttpReceiveResponse(request, nullptr)) {
                DebugLog("HttpGet ReceiveResponse failed err=%u", GetLastError());
            } else {
                DWORD status = 0, statusLen = sizeof(status);
                if (!WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                                         WINHTTP_HEADER_NAME_BY_INDEX, &status, &statusLen,
                                         WINHTTP_NO_HEADER_INDEX)) {
                    DebugLog("HttpGet QueryHeaders failed err=%u", GetLastError());
                } else if (status != 200) {
                    DebugLog("HttpGet HTTP status=%u", status);
                } else {
                    ok = true;
                    size_t total = 0;
                    char buf[16384];
                    while (ok) {
                        DWORD avail = 0;
                        if (!WinHttpQueryDataAvailable(request, &avail)) {
                            DebugLog("HttpGet QueryDataAvailable failed err=%u", GetLastError());
                            ok = false;
                            break;
                        }
                        if (avail == 0) break;
                        while (avail > 0) {
                            DWORD want = std::min<DWORD>(avail, sizeof(buf));
                            DWORD got = 0;
                            if (!WinHttpReadData(request, buf, want, &got) || got == 0) {
                                DebugLog("HttpGet ReadData failed err=%u", GetLastError());
                                ok = false;
                                break;
                            }
                            avail -= got;
                            total += got;
                            if (total > maxBytes) { ok = false; break; }
                            if (text) text->append(buf, got);
                            if (file) {
                                DWORD written = 0;
                                if (!WriteFile(file, buf, got, &written, nullptr) || written != got) {
                                    ok = false;
                                    break;
                                }
                            }
                        }
                    }
                }
            }
        }
    if (request) WinHttpCloseHandle(request);
    if (connect) WinHttpCloseHandle(connect);
    WinHttpCloseHandle(session);
    return ok;
}

static string FindAssetUrl(const Json& assets, const string& name) {
    for (const auto& a : assets.arr) {
        if (a.type != Json::Type::Object) continue;
        const Json* n = a.Find("name");
        const Json* u = a.Find("browser_download_url");
        if (n && u && n->AsString() == name) return u->AsString();
    }
    return {};
}

// 兼容无 version.json 的历史 Release：优先精确匹配带版本号产物，其次前缀匹配，最后旧文件名
static string FindExeAssetUrl(const Json& assets, const string& tagName) {
    string ver = tagName;
    if (!ver.empty() && (ver[0] == 'v' || ver[0] == 'V')) ver.erase(ver.begin());
    string exact = "YoinkForWindows-V" + ver + ".exe";
    string prefix = "YoinkForWindows-V";
    string fallback;
    for (const auto& a : assets.arr) {
        if (a.type != Json::Type::Object) continue;
        const Json* n = a.Find("name");
        const Json* u = a.Find("browser_download_url");
        if (!n || !u) continue;
        string name = n->AsString();
        if (name == exact) return u->AsString();
        if (fallback.empty() &&
            (name.compare(0, prefix.size(), prefix) == 0 || name == "YoinkForWindows.exe"))
            fallback = u->AsString();
    }
    return fallback;
}

static CheckOutcome CheckForUpdate(UpdateInfo& info) {
    string json;
    if (!HttpGet(kLatestReleaseApi, &json, nullptr, kMaxApiBytes,
                 L"User-Agent: YoinkForWindows\r\nAccept: application/vnd.github+json\r\n"))
        return CheckOutcome::Failed;

    Json root;
    bool parsed = JsonParser(json).Parse(root);
    if (!parsed || root.type != Json::Type::Object) {
        DebugLog("Update parse JSON failed size=%zu parsed=%d", json.size(), parsed ? 1 : 0);
        return CheckOutcome::Failed;
    }
    const Json* tag = root.Find("tag_name");
    const Json* html = root.Find("html_url");
    const Json* assets = root.Find("assets");
    if (!tag || !html || !assets || assets->type != Json::Type::Array) {
        DebugLog("Update missing fields tag=%d html=%d assets=%d",
                 tag ? 1 : 0, html ? 1 : 0, assets ? 1 : 0);
        return CheckOutcome::Failed;
    }

    string tagName = tag->AsString();
    string releaseUrl = html->AsString();

    // 优先读取 Release 附件 version.json（含 version 与 download_url）
    string configUrl = FindAssetUrl(*assets, "version.json");
    if (!configUrl.empty()) {
        string cfgJson;
        if (HttpGet(Utf8ToWide(configUrl), &cfgJson, nullptr, kMaxApiBytes,
                    L"User-Agent: YoinkForWindows\r\nAccept: application/json\r\n")) {
            Json cfg;
            if (JsonParser(cfgJson).Parse(cfg) && cfg.type == Json::Type::Object) {
                const Json* cv = cfg.Find("version");
                const Json* cd = cfg.Find("download_url");
                const Json* cr = cfg.Find("release_url");
                if (cv && cd && cv->type == Json::Type::String && cd->type == Json::Type::String) {
                    string verStr = cv->AsString();
                    string downloadUrl = cd->AsString();
                    int cur[3]{}, latest[3]{};
                    if (ParseVersionTriplet(APP_VERSION, cur) && ParseVersionTriplet(verStr, latest)) {
                        if (CompareTriplet(latest, cur) <= 0)
                            return CheckOutcome::UpToDate;
                        if (!downloadUrl.empty()) {
                            info.version = L"v" + Utf8ToWide(verStr);
                            info.downloadUrl = Utf8ToWide(downloadUrl);
                            info.releaseUrl = Utf8ToWide(
                                (cr && cr->type == Json::Type::String) ? cr->AsString() : releaseUrl);
                            DebugLog("UpdateAvailable(config) version=%s download=%s",
                                     verStr.c_str(), downloadUrl.c_str());
                            return CheckOutcome::Available;
                        }
                    }
                }
            }
        }
        DebugLog("Update config invalid, falling back to release assets");
    }

    // 回退：历史 Release 无 version.json 时按资产名匹配
    int cur[3]{}, latest[3]{};
    if (!ParseVersionTriplet(APP_VERSION, cur) || !ParseVersionTriplet(tagName, latest)) {
        DebugLog("Update bad version tag=%s", tagName.c_str());
        return CheckOutcome::Failed;
    }
    if (CompareTriplet(latest, cur) <= 0)
        return CheckOutcome::UpToDate;

    string downloadUrl = FindExeAssetUrl(*assets, tagName);
    if (downloadUrl.empty()) return CheckOutcome::UpToDate; // 无匹配产物则不提示

    info.version = Utf8ToWide(tagName);
    info.downloadUrl = Utf8ToWide(downloadUrl);
    info.releaseUrl = Utf8ToWide(releaseUrl);
    DebugLog("UpdateAvailable latest=%s download=%s", tagName.c_str(), downloadUrl.c_str());
    return CheckOutcome::Available;
}

static DWORD WINAPI UpdateCheckThread(LPVOID param) {
    bool manual = (param != nullptr);
    UpdateInfo info;
    CheckOutcome outcome = CheckForUpdate(info);
    if (outcome == CheckOutcome::Available) g_updateInfo = std::move(info);
    UpdateResult result = outcome == CheckOutcome::Available ? UpdateResult::Available
                        : outcome == CheckOutcome::UpToDate  ? UpdateResult::UpToDate
                                                             : UpdateResult::CheckFailed;
    PostResult(result, manual);
    return 0;
}

void StartUpdateCheck(bool manual) {
    // 旧进程运行时无法删除自己重命名后的 .old，改由更新后的新进程启动时清理
    wchar_t exePath[MAX_PATH]{};
    DWORD exeLen = GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    if (exeLen > 0 && exeLen < MAX_PATH) {
        wstring oldExe = wstring(exePath, exeLen) + L".old";
        if (PathExists(oldExe)) DeleteFileW(oldExe.c_str());
    }
    if (g_updateBusy.exchange(true)) return;
    long long now = static_cast<long long>(time(nullptr));
    if (!manual && g_app.settings.lastUpdateCheck > 0 &&
        now - g_app.settings.lastUpdateCheck < kCheckIntervalSec) {
        g_updateBusy = false;
        return;
    }
    g_app.settings.lastUpdateCheck = now;
    SaveSettings();
    HANDLE thread = CreateThread(nullptr, 0, UpdateCheckThread,
                                 reinterpret_cast<LPVOID>(static_cast<UINT_PTR>(manual ? 1 : 0)), 0, nullptr);
    if (!thread) {
        g_updateBusy = false;
        if (manual) PostResult(UpdateResult::CheckFailed, true);
    } else {
        CloseHandle(thread);
    }
}

void OnUpdateResult(UpdateResult result, bool manual) {
    g_updateBusy = false;
    HWND owner = g_app.hwndSettings ? g_app.hwndSettings : g_app.hwndHost;

    switch (result) {
        case UpdateResult::UpToDate:
            if (manual) {
                wstring msg = TrFmt(StrId::MsgUpToDateFmt, APP_VERSION_W);
                MessageBoxW(owner, msg.c_str(), Tr(StrId::CheckUpdate), MB_OK | MB_ICONINFORMATION);
            }
            break;
        case UpdateResult::CheckFailed:
            if (manual)
                MessageBoxW(owner, Tr(StrId::MsgCheckFailed),
                            Tr(StrId::CheckUpdate), MB_OK | MB_ICONWARNING);
            else
                DebugLog("Auto update check failed");
            break;
        case UpdateResult::Available: {
            wstring msg = TrFmt(StrId::MsgNewVersionFmt, g_updateInfo.version);
            if (MessageBoxW(owner, msg.c_str(), Tr(StrId::MsgNewVersionTitle), MB_YESNO | MB_ICONINFORMATION) == IDYES)
                ApplyAvailableUpdate();
            break;
        }
        case UpdateResult::ApplyFailed:
        case UpdateResult::NoPermission: {
            wstring msg = Tr(result == UpdateResult::NoPermission ? StrId::MsgNoPermission : StrId::MsgApplyFailed);
            MessageBoxW(owner, msg.c_str(), Tr(StrId::MsgUpdateFailedTitle), MB_OK | MB_ICONWARNING);
            OpenReleasePage();
            break;
        }
    }
}

static DWORD WINAPI ApplyUpdateThread(LPVOID) {
    wchar_t exePath[MAX_PATH]{};
    DWORD n = GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) {
        PostResult(UpdateResult::ApplyFailed, true);
        return 0;
    }
    wstring curExe(exePath, n);
    wstring newExe = curExe + L".new";
    wstring oldExe = curExe + L".old";

    HANDLE file = CreateFileW(newExe.c_str(), GENERIC_WRITE, 0, nullptr,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        DebugLog("Update cannot write next to exe: %ls", newExe.c_str());
        PostResult(UpdateResult::NoPermission, true);
        return 0;
    }

    bool downloaded = HttpGet(g_updateInfo.downloadUrl, nullptr, file, kMaxExeBytes,
                              L"User-Agent: YoinkForWindows\r\n");
    LARGE_INTEGER size{};
    if (downloaded) downloaded = GetFileSizeEx(file, &size) && size.QuadPart > 4096;
    CloseHandle(file);

    // 校验 PE 头（MZ），避免把 GitHub 错误页当成 exe
    if (downloaded) {
        HANDLE check = CreateFileW(newExe.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                   OPEN_EXISTING, 0, nullptr);
        if (check != INVALID_HANDLE_VALUE) {
            char magic[2]{};
            DWORD read = 0;
            if (!ReadFile(check, magic, 2, &read, nullptr) || read != 2 ||
                magic[0] != 'M' || magic[1] != 'Z')
                downloaded = false;
            CloseHandle(check);
        } else {
            downloaded = false;
        }
    }
    if (!downloaded) {
        DeleteFileW(newExe.c_str());
        PostResult(UpdateResult::ApplyFailed, true);
        return 0;
    }

    // 运行中的 exe 不能直接覆盖，但允许重命名；失败时逐步回滚
    if (!MoveFileExW(curExe.c_str(), oldExe.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        DeleteFileW(newExe.c_str());
        PostResult(UpdateResult::ApplyFailed, true);
        return 0;
    }
    if (!MoveFileExW(newExe.c_str(), curExe.c_str(), MOVEFILE_REPLACE_EXISTING)) {
        MoveFileExW(oldExe.c_str(), curExe.c_str(), MOVEFILE_REPLACE_EXISTING);
        DeleteFileW(newExe.c_str());
        PostResult(UpdateResult::ApplyFailed, true);
        return 0;
    }
    DeleteFileW(oldExe.c_str()); // 尝试立即删除；若旧进程仍占用则由新进程启动时清理

    // 释放单实例互斥体，否则新进程会误判已有实例而立即退出
    if (g_app.hSingleInstanceMutex) {
        CloseHandle(g_app.hSingleInstanceMutex);
        g_app.hSingleInstanceMutex = nullptr;
    }
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    wstring cmd = L"\"" + curExe + L"\"";
    BOOL started = CreateProcessW(nullptr, &cmd[0], nullptr, nullptr, FALSE,
                                  0, nullptr, nullptr, &si, &pi);
    if (started) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    } else {
        MessageBoxW(g_app.hwndSettings ? g_app.hwndSettings : g_app.hwndHost,
                    Tr(StrId::MsgRestartFailed),
                    Tr(StrId::MsgUpdateDoneTitle), MB_OK | MB_ICONINFORMATION);
    }
    if (g_app.hwndHost && IsWindow(g_app.hwndHost))
        PostMessageW(g_app.hwndHost, WM_CLOSE, 0, 0);
    return 0;
}

void ApplyAvailableUpdate() {
    if (g_updateInfo.downloadUrl.empty() || g_updateInfo.version.empty()) {
        OpenReleasePage();
        return;
    }
    HANDLE thread = CreateThread(nullptr, 0, ApplyUpdateThread, nullptr, 0, nullptr);
    if (!thread) {
        PostResult(UpdateResult::ApplyFailed, true);
    } else {
        CloseHandle(thread);
    }
}

} // namespace fdrag
