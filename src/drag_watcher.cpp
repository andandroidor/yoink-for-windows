#include "app.h"
#include <unordered_set>

namespace fdrag {

// ==================== 系统级 OLE 拖放轮询 ====================
// Windows 的 DoDragDrop 在拖放发起线程的 UI 线程上创建隐藏窗口
// （类名 CLIPBRDWNDCLASS）并 SetCapture；移动窗口/选文本/滚动的 capture 不同。
// 相比透明判定窗 + RegisterDragDrop，不依赖 OLE 命中测试，不会被前台窗口压住，
// 也不会触发全屏勿扰模式。
// 参考：Woink (volkov-danil/woink) DragMonitor.cs

static constexpr UINT DRAG_POLL_INTERVAL_MS = 40;
static constexpr wchar_t OleDragCaptureClass[] = L"CLIPBRDWNDCLASS";

static bool IsOleDragInThread(DWORD threadId) {
    if (threadId == 0) return false;
    GUITHREADINFO gi{};
    gi.cbSize = sizeof(gi);
    if (!GetGUIThreadInfo(threadId, &gi) || gi.hwndCapture == nullptr) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(gi.hwndCapture, &pid);
    if (pid == GetCurrentProcessId()) return false; // 本程序自身拖出由暂存窗处理
    wchar_t cls[64]{};
    GetClassNameW(gi.hwndCapture, cls, _countof(cls));
    return wcscmp(cls, OleDragCaptureClass) == 0;
}

// 拖放源的 DoDragDrop 线程可能与"按下时光标下窗口所属线程"不同（例如跨线程 UI、
// 合成 OLE 拖放）。枚举顶层窗口找出当前被 capture 的 CLIPBRDWNDCLASS，覆盖所有来源。
static bool Found = false;
static BOOL CALLBACK EnumOleCaptureProc(HWND hwnd, LPARAM) {
    if (Found) return FALSE;
    wchar_t cls[64]{};
    GetClassNameW(hwnd, cls, _countof(cls));
    if (wcscmp(cls, OleDragCaptureClass) != 0) return TRUE;
    DWORD pid = 0;
    DWORD tid = GetWindowThreadProcessId(hwnd, &pid);
    if (pid == GetCurrentProcessId()) return TRUE; // 忽略自身拖出
    GUITHREADINFO gi{};
    gi.cbSize = sizeof(gi);
    if (GetGUIThreadInfo(tid, &gi) && gi.hwndCapture == hwnd) {
        Found = true;
        return FALSE;
    }
    return TRUE;
}

static bool IsOleDragCaptureAnywhere() {
    Found = false;
    EnumWindows(EnumOleCaptureProc, 0);
    return Found;
}

// OLE capture 在长拖放中可能短暂切换，连续多次未命中才判定拖放结束（去抖）
static constexpr int END_DEBOUNCE_TICKS = 5; // 5 × 40ms = 200ms
static int g_inactiveTicks = 0;

// ==================== --log 全量信号诊断 ====================

static ULONGLONG g_lastDiagTick = 0;
static std::unordered_set<DWORD> g_diagSeenThreads;
static int g_diagLines = 0;

// DebugLog 使用窄字符 fprintf，宽字符类名必须先转 UTF-8，否则只打印首字节
static std::string ClsText(HWND hwnd) {
    wchar_t buf[64]{};
    if (hwnd) GetClassNameW(hwnd, buf, _countof(buf));
    return WideToUtf8(buf);
}

static BOOL CALLBACK DiagEnumProc(HWND hwnd, LPARAM) {
    if (g_diagLines >= 12) return FALSE;
    wchar_t cls[64]{};
    GetClassNameW(hwnd, cls, _countof(cls));
    DWORD pid = 0;
    DWORD tid = GetWindowThreadProcessId(hwnd, &pid);
    if (tid == 0 || !g_diagSeenThreads.insert(tid).second) return TRUE;

    GUITHREADINFO gi{};
    gi.cbSize = sizeof(gi);
    if (!GetGUIThreadInfo(tid, &gi)) return TRUE;
    if (gi.hwndCapture) {
        std::string winCls = WideToUtf8(cls);
        std::string capCls = ClsText(gi.hwndCapture);
        DebugLog("  DiagCapture tid=%u pid=%u winCls='%s' cap=%p capCls='%s'",
                 tid, pid, winCls.c_str(), gi.hwndCapture, capCls.c_str());
        ++g_diagLines;
    } else if (wcscmp(cls, OleDragCaptureClass) == 0) {
        DebugLog("  DiagOleWinUncaptured tid=%u pid=%u hwnd=%p", tid, pid, hwnd);
        ++g_diagLines;
    }
    return TRUE;
}

static void LogDragDiag(const POINT& pt, DWORD underTid, DWORD fgTid) {
    short al = GetAsyncKeyState(VK_LBUTTON), ar = GetAsyncKeyState(VK_RBUTTON);
    HWND fg = GetForegroundWindow();
    DWORD fgPid = 0, underPid = 0;
    GetWindowThreadProcessId(fg, &fgPid);
    HWND under = WindowFromPoint(pt);
    GetWindowThreadProcessId(under, &underPid);
    std::string underCls = ClsText(under);
    std::string fgCls = ClsText(fg);

    DebugLog("Diag asyncL=0x%04X asyncR=0x%04X pt=(%ld,%ld) under='%s' pid=%u tid=%u "
             "fg='%s' pid=%u tid=%u detected=%d shelfVisible=%d",
             static_cast<unsigned short>(al), static_cast<unsigned short>(ar),
             pt.x, pt.y, underCls.c_str(), underPid, underTid,
             fgCls.c_str(), fgPid, fgTid,
             g_app.oleDragDetected ? 1 : 0, g_app.shelfVisible ? 1 : 0);

    g_diagSeenThreads.clear();
    g_diagLines = 0;
    EnumWindows(DiagEnumProc, 0);
}

void PollOleDrag() {
    POINT pt{};
    GetCursorPos(&pt);
    bool moved = (g_app.lastPollCursor.x != pt.x || g_app.lastPollCursor.y != pt.y);
    if (moved) {
        g_app.lastPollCursor = pt;
        g_app.lastMoveTick = GetTickCount64();
    }

    HWND under = WindowFromPoint(pt);
    DWORD underTid = under ? GetWindowThreadProcessId(under, nullptr) : 0;
    g_app.pollThreadId = underTid;
    DWORD fgThread = GetWindowThreadProcessId(GetForegroundWindow(), nullptr);
    bool oleActive = IsOleDragInThread(underTid) ||
                     IsOleDragInThread(fgThread) ||
                     IsOleDragCaptureAnywhere();

    if (g_debugLog) {
        bool keyDown = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0 ||
                       (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0;
        bool active = keyDown || g_app.oleDragDetected || oleActive;
        ULONGLONG now = GetTickCount64();
        ULONGLONG interval = active ? DRAG_POLL_INTERVAL_MS : 2000;
        if (now - g_lastDiagTick >= interval) {
            g_lastDiagTick = now;
            LogDragDiag(pt, underTid, fgThread);
        }
    }

    if (oleActive) {
        g_inactiveTicks = 0;
        if (!g_app.oleDragDetected) {
            // 排除静止的剪贴板操作：要求鼠标键按下或最近 500ms 内光标有位移
            bool mouseDown = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0 ||
                             (GetAsyncKeyState(VK_RBUTTON) & 0x8000) != 0;
            if (mouseDown || GetTickCount64() - g_app.lastMoveTick <= 500) {
                g_app.oleDragDetected = true;
                DebugLog("OleDragPoll CLIPBRDWNDCLASS detected fgThread=%u", fgThread);
                PostHostMessage(WM_APP_DRAG_CONFIRMED);
            }
        }
    } else if (g_app.oleDragDetected) {
        if (++g_inactiveTicks >= END_DEBOUNCE_TICKS) {
            g_inactiveTicks = 0;
            g_app.oleDragDetected = false;
            DebugLog("OleDragPoll capture released (debounced)");
            PostHostMessage(WM_APP_DRAG_ENDED);
        }
    }
}

bool StartDragWatcher() {
    if (g_app.dragWatcherStarted) return true;
    if (!g_app.hwndHost) return false;
    if (SetTimer(g_app.hwndHost, IDT_DRAG_POLL, DRAG_POLL_INTERVAL_MS, nullptr) == 0)
        return false;
    g_app.dragWatcherStarted = true;
    DebugLog("OleDragPoll started interval=%u", DRAG_POLL_INTERVAL_MS);
    return true;
}

void StopDragWatcher() {
    if (!g_app.dragWatcherStarted) return;
    KillTimer(g_app.hwndHost, IDT_DRAG_POLL);
    g_app.dragWatcherStarted = false;
    g_app.oleDragDetected = false;
    g_inactiveTicks = 0;
    DebugLog("OleDragPoll stopped");
}

} // namespace fdrag
