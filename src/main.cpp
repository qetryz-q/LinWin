#define UNICODE
#define _UNICODE
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include <windows.h>
#include <dwmapi.h>
#include <shellapi.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#ifndef DWMWA_EXTENDED_FRAME_BOUNDS
#define DWMWA_EXTENDED_FRAME_BOUNDS 9
#endif
#ifndef DWMWA_CLOAKED
#define DWMWA_CLOAKED 14
#endif
#ifndef DWMWA_BORDER_COLOR
#define DWMWA_BORDER_COLOR 34
#endif
#ifndef DWMWA_COLOR_DEFAULT
#define DWMWA_COLOR_DEFAULT 0xFFFFFFFFu
#endif
#ifndef SPI_GETACTIVEWINDOWTRACKING
#define SPI_GETACTIVEWINDOWTRACKING 0x1000
#endif
#ifndef SPI_SETACTIVEWINDOWTRACKING
#define SPI_SETACTIVEWINDOWTRACKING 0x1001
#endif
#ifndef SPI_GETACTIVEWNDTRKZORDER
#define SPI_GETACTIVEWNDTRKZORDER 0x100C
#endif
#ifndef SPI_SETACTIVEWNDTRKZORDER
#define SPI_SETACTIVEWNDTRKZORDER 0x100D
#endif
#ifndef SPI_GETACTIVEWNDTRKTIMEOUT
#define SPI_GETACTIVEWNDTRKTIMEOUT 0x2002
#endif
#ifndef SPI_SETACTIVEWNDTRKTIMEOUT
#define SPI_SETACTIVEWNDTRKTIMEOUT 0x2003
#endif

namespace {

constexpr UINT WM_APP_TRAY        = WM_APP + 1;
constexpr UINT WM_APP_DRAG_START  = WM_APP + 2;
constexpr UINT WM_APP_DRAG_MOVE   = WM_APP + 3;
constexpr UINT WM_APP_DRAG_END    = WM_APP + 4;
constexpr UINT WM_APP_LOWER_WIN   = WM_APP + 5;

constexpr UINT_PTR TIMER_RETILE   = 1;
constexpr UINT_PTR TIMER_NEWWIN   = 2;

enum MenuId : UINT {
    IDM_PAUSE = 1001,
    IDM_TILING,
    IDM_FFM,
    IDM_FFM_RAISE,
    IDM_ALT_DRAG,
    IDM_CURSOR_MON,
    IDM_BORDER,
    IDM_RETILE_NOW,
    IDM_OPEN_CFG,
    IDM_RELOAD_CFG,
    IDM_EXIT
};

enum HotkeyId : int {
    HK_CLOSE = 1,
    HK_TOGGLE_TILE,
    HK_TOGGLE_FLOAT,
    HK_TOGGLE_PIN,
    HK_TOGGLE_MAX,
    HK_MAKE_MASTER,
    HK_RATIO_DEC,
    HK_RATIO_INC,
    HK_RETILE
};

enum class DragMode : int { None = 0, Move = 1, Resize = 2 };

struct Config {
    bool enabled = true;
    bool altDrag = true;
    bool focusFollowsMouse = true;
    bool ffmAutoRaise = false;
    DWORD ffmDelayMs = 90;
    bool cursorMonitorSpawn = true;
    bool autoTiling = false;
    bool activeBorder = true;
    COLORREF borderColor = RGB(0x89, 0xB4, 0xFA);
    int gapInner = 10;
    int gapOuter = 10;
    double masterRatio = 0.55;
    std::set<std::wstring> ignoreProcesses = {
        L"searchhost.exe", L"startmenuexperiencehost.exe", L"shellexperiencehost.exe",
        L"lockapp.exe", L"screenclippinghost.exe", L"snippingtool.exe",
        L"textinputhost.exe", L"taskmgr.exe", L"linwin.exe"
    };
};

Config g_cfg;
HWND g_msgWnd = nullptr;
HICON g_trayIcon = nullptr;
NOTIFYICONDATAW g_nid{};
HHOOK g_mouseHook = nullptr;
HWINEVENTHOOK g_evShow = nullptr;
HWINEVENTHOOK g_evDestroy = nullptr;
HWINEVENTHOOK g_evFg = nullptr;
HWINEVENTHOOK g_evMin = nullptr;

// Original Windows focus-follows-mouse settings to restore on exit
BOOL g_origFfmTracking = FALSE;
BOOL g_origFfmZOrder = FALSE;
DWORD g_origFfmTimeout = 0;
bool g_savedFfmOrig = false;

// Drag state shared between WH_MOUSE_LL and message loop
std::atomic<int> g_dragMode{0};
std::atomic<int> g_dragCurX{0};
std::atomic<int> g_dragCurY{0};
std::atomic<bool> g_dragMovePending{false};
HWND g_dragHwnd = nullptr;
POINT g_dragStartPt{};
RECT g_dragStartRect{};
int g_resizeEdgeX = 0; // -1 left, 0 none, +1 right
int g_resizeEdgeY = 0; // -1 top,  0 none, +1 bottom

// Window tracking
std::set<HWND> g_seenWindows;
std::set<HWND> g_pendingNewWindows;
std::set<HWND> g_floatingWindows;
std::set<HWND> g_borderedWindows;
std::set<HWND> g_pinnedWindows;
std::map<HMONITOR, HWND> g_masterPerMonitor;
HWND g_lastBorderedFg = nullptr;
std::wstring g_cfgPath;

std::wstring ToLower(std::wstring s) {
    std::transform(s.begin(), s.end(), s.begin(), [](wchar_t c) {
        return static_cast<wchar_t>(towlower(c));
    });
    return s;
}

std::wstring Trim(const std::wstring& s) {
    size_t a = s.find_first_not_of(L" \t\r\n");
    if (a == std::wstring::npos) return L"";
    size_t b = s.find_last_not_of(L" \t\r\n");
    return s.substr(a, b - a + 1);
}

std::wstring GetExeDir() {
    wchar_t buf[MAX_PATH]{};
    DWORD len = GetModuleFileNameW(nullptr, buf, MAX_PATH);
    std::wstring path(buf, len);
    size_t pos = path.find_last_of(L"\\/");
    return (pos == std::wstring::npos) ? L"." : path.substr(0, pos);
}

std::wstring GetProcessNameLower(HWND hwnd) {
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (!pid) return L"";
    HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!hProc) return L"";
    wchar_t buf[MAX_PATH]{};
    DWORD sz = MAX_PATH;
    std::wstring name;
    if (QueryFullProcessImageNameW(hProc, 0, buf, &sz)) {
        std::wstring full(buf, sz);
        size_t pos = full.find_last_of(L"\\/");
        name = ToLower(pos == std::wstring::npos ? full : full.substr(pos + 1));
    }
    CloseHandle(hProc);
    return name;
}

std::wstring GetClassNameStr(HWND hwnd) {
    wchar_t buf[256]{};
    int len = GetClassNameW(hwnd, buf, 256);
    return std::wstring(buf, len > 0 ? len : 0);
}

bool IsCloaked(HWND hwnd) {
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked)))) {
        return cloaked != 0;
    }
    return false;
}

bool IsSystemShellClass(const std::wstring& cls) {
    static const std::set<std::wstring> kSkip = {
        L"Shell_TrayWnd", L"Shell_SecondaryTrayWnd", L"Progman", L"WorkerW",
        L"DV2ControlHost", L"MsgrIMEWindowClass", L"SysShadow", L"Button",
        L"Windows.UI.Core.CoreWindow", L"MultitaskingViewFrame",
        L"ForegroundStaging", L"TaskListThumbnailWnd",
        L"NotifyIconOverflowWindow", L"TopLevelWindowForOverflowXamlIsland",
        L"Xaml_WindowedPopupClass", L"tooltips_class32", L"#32768",
        L"TaskSwitcherWnd", L"TaskSwitcherOverlayWnd"
    };
    return kSkip.find(cls) != kSkip.end();
}

bool IsFullscreenWindow(HWND hwnd) {
    RECT wr{};
    if (!GetWindowRect(hwnd, &wr)) return false;
    HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) return false;
    bool covers = wr.left <= mi.rcMonitor.left && wr.top <= mi.rcMonitor.top &&
                  wr.right >= mi.rcMonitor.right && wr.bottom >= mi.rcMonitor.bottom;
    if (!covers) return false;
    LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    return (style & WS_CAPTION) != WS_CAPTION;
}

bool IsDraggableWindow(HWND hwnd) {
    if (!hwnd || hwnd == g_msgWnd || !IsWindow(hwnd) || !IsWindowVisible(hwnd)) return false;
    if (IsCloaked(hwnd)) return false;
    LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    if (style & WS_CHILD) return false;
    std::wstring cls = GetClassNameStr(hwnd);
    if (IsSystemShellClass(cls)) return false;
    return true;
}

bool IsTileableWindow(HWND hwnd) {
    if (!IsDraggableWindow(hwnd) || IsIconic(hwnd)) return false;
    if (IsFullscreenWindow(hwnd)) return false;

    LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    LONG_PTR exStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);

    if (exStyle & WS_EX_TOOLWINDOW) return false;
    if (exStyle & WS_EX_NOACTIVATE) return false;
    if (GetWindow(hwnd, GW_OWNER) != nullptr && !(exStyle & WS_EX_APPWINDOW)) return false;

    // Must be resizable or maximizable (skips small fixed popups/dialogs)
    if (!(style & WS_THICKFRAME) && !(style & WS_MAXIMIZEBOX)) return false;

    std::wstring cls = GetClassNameStr(hwnd);
    if (cls == L"#32770") return false; // Standard modal dialogs stay floating

    std::wstring proc = GetProcessNameLower(hwnd);
    if (!proc.empty() && g_cfg.ignoreProcesses.count(proc)) return false;

    return true;
}

void GetDwmBorderPadding(HWND hwnd, int& padL, int& padT, int& padR, int& padB) {
    padL = padT = padR = padB = 0;
    RECT wr{}, er{};
    if (!GetWindowRect(hwnd, &wr)) return;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &er, sizeof(er)))) {
        padL = er.left - wr.left;
        padT = er.top - wr.top;
        padR = wr.right - er.right;
        padB = wr.bottom - er.bottom;
    }
}

void ApplyBorderColor(HWND hwnd, COLORREF color) {
    if (!hwnd || !IsWindow(hwnd)) return;
    if (SUCCEEDED(DwmSetWindowAttribute(hwnd, DWMWA_BORDER_COLOR, &color, sizeof(color)))) {
        if (color == DWMWA_COLOR_DEFAULT) {
            g_borderedWindows.erase(hwnd);
        } else {
            g_borderedWindows.insert(hwnd);
        }
    }
}

void ResetAllBorders() {
    for (HWND h : g_borderedWindows) {
        if (IsWindow(h)) {
            COLORREF def = DWMWA_COLOR_DEFAULT;
            DwmSetWindowAttribute(h, DWMWA_BORDER_COLOR, &def, sizeof(def));
        }
    }
    g_borderedWindows.clear();
    g_lastBorderedFg = nullptr;
}

void UpdateActiveBorder(HWND fg) {
    if (!g_cfg.enabled || !g_cfg.activeBorder) {
        if (!g_borderedWindows.empty()) ResetAllBorders();
        return;
    }
    if (g_lastBorderedFg && g_lastBorderedFg != fg && IsWindow(g_lastBorderedFg)) {
        ApplyBorderColor(g_lastBorderedFg, DWMWA_COLOR_DEFAULT);
    }
    if (fg && IsDraggableWindow(fg) && !IsFullscreenWindow(fg)) {
        ApplyBorderColor(fg, g_cfg.borderColor);
        g_lastBorderedFg = fg;
    } else {
        g_lastBorderedFg = nullptr;
    }
}

void ApplyFocusFollowsMouse() {
    if (!g_savedFfmOrig) {
        SystemParametersInfoW(SPI_GETACTIVEWINDOWTRACKING, 0, &g_origFfmTracking, 0);
        SystemParametersInfoW(SPI_GETACTIVEWNDTRKZORDER, 0, &g_origFfmZOrder, 0);
        SystemParametersInfoW(SPI_GETACTIVEWNDTRKTIMEOUT, 0, &g_origFfmTimeout, 0);
        g_savedFfmOrig = true;
    }
    BOOL track = (g_cfg.enabled && g_cfg.focusFollowsMouse) ? TRUE : g_origFfmTracking;
    BOOL raise = (g_cfg.enabled && g_cfg.focusFollowsMouse)
                     ? (g_cfg.ffmAutoRaise ? TRUE : FALSE)
                     : g_origFfmZOrder;
    DWORD delay = (g_cfg.enabled && g_cfg.focusFollowsMouse) ? g_cfg.ffmDelayMs : g_origFfmTimeout;

    SystemParametersInfoW(SPI_SETACTIVEWINDOWTRACKING, 0, reinterpret_cast<PVOID>(static_cast<UINT_PTR>(track)), 0);
    SystemParametersInfoW(SPI_SETACTIVEWNDTRKZORDER, 0, reinterpret_cast<PVOID>(static_cast<UINT_PTR>(raise)), 0);
    SystemParametersInfoW(SPI_SETACTIVEWNDTRKTIMEOUT, 0, reinterpret_cast<PVOID>(static_cast<UINT_PTR>(delay)), 0);
}

void RestoreFocusFollowsMouse() {
    if (!g_savedFfmOrig) return;
    SystemParametersInfoW(SPI_SETACTIVEWINDOWTRACKING, 0, reinterpret_cast<PVOID>(static_cast<UINT_PTR>(g_origFfmTracking)), 0);
    SystemParametersInfoW(SPI_SETACTIVEWNDTRKZORDER, 0, reinterpret_cast<PVOID>(static_cast<UINT_PTR>(g_origFfmZOrder)), 0);
    SystemParametersInfoW(SPI_SETACTIVEWNDTRKTIMEOUT, 0, reinterpret_cast<PVOID>(static_cast<UINT_PTR>(g_origFfmTimeout)), 0);
}

void CancelAltMenuActivation() {
    INPUT inputs[2]{};
    inputs[0].type = INPUT_KEYBOARD;
    inputs[0].ki.wVk = 0xE8; // Unassigned VK cancels Alt menubar focus cleanly
    inputs[1].type = INPUT_KEYBOARD;
    inputs[1].ki.wVk = 0xE8;
    inputs[1].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(2, inputs, sizeof(INPUT));
}

void MoveWindowToCursorMonitor(HWND hwnd) {
    if (!IsTileableWindow(hwnd)) return;
    POINT pt{};
    if (!GetCursorPos(&pt)) return;
    HMONITOR cursorMon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
    HMONITOR winMon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    if (cursorMon == winMon) return;

    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(cursorMon, &mi)) return;

    bool wasZoomed = IsZoomed(hwnd) != FALSE;
    if (wasZoomed) ShowWindow(hwnd, SW_RESTORE);

    RECT wr{};
    if (!GetWindowRect(hwnd, &wr)) return;
    int w = wr.right - wr.left;
    int h = wr.bottom - wr.top;
    int workW = mi.rcWork.right - mi.rcWork.left;
    int workH = mi.rcWork.bottom - mi.rcWork.top;

    if (w > workW - 20) w = std::max(320, workW - 20);
    if (h > workH - 20) h = std::max(240, workH - 20);

    int x = mi.rcWork.left + (workW - w) / 2;
    int y = mi.rcWork.top + (workH - h) / 2;

    SetWindowPos(hwnd, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
    if (wasZoomed) ShowWindow(hwnd, SW_MAXIMIZE);
}

void TileMonitor(HMONITOR mon) {
    if (!g_cfg.enabled || !g_cfg.autoTiling || !mon) return;
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) return;

    struct CollectCtx {
        HMONITOR mon;
        std::vector<HWND> wins;
    } ctx{mon, {}};

    EnumWindows([](HWND hwnd, LPARAM lp) -> BOOL {
        auto* c = reinterpret_cast<CollectCtx*>(lp);
        if (!IsTileableWindow(hwnd)) return TRUE;
        if (g_floatingWindows.count(hwnd)) return TRUE;
        if (MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST) == c->mon) {
            c->wins.push_back(hwnd);
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));

    if (ctx.wins.empty()) return;

    // Place designated master first if still alive on this monitor
    auto itM = g_masterPerMonitor.find(mon);
    if (itM != g_masterPerMonitor.end()) {
        auto pos = std::find(ctx.wins.begin(), ctx.wins.end(), itM->second);
        if (pos != ctx.wins.end() && pos != ctx.wins.begin()) {
            std::rotate(ctx.wins.begin(), pos, pos + 1);
        } else if (pos == ctx.wins.end()) {
            g_masterPerMonitor[mon] = ctx.wins[0];
        }
    } else {
        g_masterPerMonitor[mon] = ctx.wins[0];
    }

    int outer = g_cfg.gapOuter;
    int inner = g_cfg.gapInner;
    int wx = mi.rcWork.left + outer;
    int wy = mi.rcWork.top + outer;
    int ww = (mi.rcWork.right - mi.rcWork.left) - 2 * outer;
    int wh = (mi.rcWork.bottom - mi.rcWork.top) - 2 * outer;
    if (ww < 200 || wh < 200) return;

    auto placeWin = [](HWND hwnd, int x, int y, int w, int h) {
        if (IsZoomed(hwnd)) ShowWindow(hwnd, SW_RESTORE);
        int pL, pT, pR, pB;
        GetDwmBorderPadding(hwnd, pL, pT, pR, pB);
        SetWindowPos(hwnd, nullptr, x - pL, y - pT, w + pL + pR, h + pT + pB,
                     SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
    };

    size_t n = ctx.wins.size();
    if (n == 1) {
        placeWin(ctx.wins[0], wx, wy, ww, wh);
        return;
    }

    int masterW = static_cast<int>(std::round((ww - inner) * g_cfg.masterRatio));
    int stackX = wx + masterW + inner;
    int stackW = ww - masterW - inner;

    placeWin(ctx.wins[0], wx, wy, masterW, wh);

    size_t stackCount = n - 1;
    int totalInner = inner * static_cast<int>(stackCount - 1);
    int itemH = (wh - totalInner) / static_cast<int>(stackCount);
    int curY = wy;
    for (size_t i = 1; i < n; ++i) {
        int h = (i == n - 1) ? (wy + wh - curY) : itemH;
        placeWin(ctx.wins[i], stackX, curY, stackW, h);
        curY += h + inner;
    }
}

void TileAllMonitors() {
    if (!g_cfg.enabled || !g_cfg.autoTiling) return;
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR mon, HDC, LPRECT, LPARAM) -> BOOL {
        TileMonitor(mon);
        return TRUE;
    }, 0);
}

void ScheduleRetile(UINT ms = 75) {
    if (g_msgWnd && g_cfg.enabled && g_cfg.autoTiling) {
        SetTimer(g_msgWnd, TIMER_RETILE, ms, nullptr);
    }
}

COLORREF ParseHexColor(const std::wstring& hex, COLORREF fallback) {
    std::wstring s = Trim(hex);
    if (!s.empty() && s[0] == L'#') s.erase(0, 1);
    if (s.size() != 6) return fallback;
    try {
        unsigned long v = std::stoul(s, nullptr, 16);
        return RGB((v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF);
    } catch (...) {
        return fallback;
    }
}

void WriteDefaultConfig(const std::wstring& path) {
    std::wofstream f(path);
    if (!f) return;
    f << L"# LinWin - Portable Linux Window Behavior for Windows\n"
      << L"# Edit and click 'Reload Config' in the tray menu.\n\n"
      << L"alt_drag=1\n"
      << L"focus_follows_mouse=1\n"
      << L"ffm_auto_raise=0\n"
      << L"ffm_delay_ms=90\n"
      << L"cursor_monitor_spawn=1\n"
      << L"auto_tiling=0\n"
      << L"active_border=1\n"
      << L"border_color=#89B4FA\n"
      << L"gap_inner=10\n"
      << L"gap_outer=10\n"
      << L"master_ratio=0.55\n"
      << L"ignore_processes=searchhost.exe,startmenuexperiencehost.exe,shellexperiencehost.exe,lockapp.exe,screenclippinghost.exe,snippingtool.exe,textinputhost.exe,taskmgr.exe,linwin.exe\n";
}

void LoadConfig() {
    g_cfgPath = GetExeDir() + L"\\linwin.ini";
    std::wifstream f(g_cfgPath);
    if (!f) {
        WriteDefaultConfig(g_cfgPath);
        return;
    }
    std::wstring line;
    while (std::getline(f, line)) {
        line = Trim(line);
        if (line.empty() || line[0] == L'#' || line[0] == L';') continue;
        size_t eq = line.find(L'=');
        if (eq == std::wstring::npos) continue;
        std::wstring k = ToLower(Trim(line.substr(0, eq)));
        std::wstring v = Trim(line.substr(eq + 1));

        auto asBool = [](const std::wstring& s) {
            std::wstring l = ToLower(s);
            return l == L"1" || l == L"true" || l == L"yes" || l == L"on";
        };

        try {
            if (k == L"alt_drag") g_cfg.altDrag = asBool(v);
            else if (k == L"focus_follows_mouse") g_cfg.focusFollowsMouse = asBool(v);
            else if (k == L"ffm_auto_raise") g_cfg.ffmAutoRaise = asBool(v);
            else if (k == L"ffm_delay_ms") g_cfg.ffmDelayMs = static_cast<DWORD>(std::clamp(std::stoi(v), 0, 2000));
            else if (k == L"cursor_monitor_spawn") g_cfg.cursorMonitorSpawn = asBool(v);
            else if (k == L"auto_tiling") g_cfg.autoTiling = asBool(v);
            else if (k == L"active_border") g_cfg.activeBorder = asBool(v);
            else if (k == L"border_color") g_cfg.borderColor = ParseHexColor(v, g_cfg.borderColor);
            else if (k == L"gap_inner") g_cfg.gapInner = std::clamp(std::stoi(v), 0, 64);
            else if (k == L"gap_outer") g_cfg.gapOuter = std::clamp(std::stoi(v), 0, 64);
            else if (k == L"master_ratio") g_cfg.masterRatio = std::clamp(std::stod(v), 0.25, 0.75);
            else if (k == L"ignore_processes") {
                g_cfg.ignoreProcesses.clear();
                std::wstringstream ss(v);
                std::wstring item;
                while (std::getline(ss, item, L',')) {
                    item = ToLower(Trim(item));
                    if (!item.empty()) g_cfg.ignoreProcesses.insert(item);
                }
            }
        } catch (...) {}
    }
}

void SaveConfig() {
    std::wofstream f(g_cfgPath);
    if (!f) return;
    wchar_t hexBuf[16]{};
    swprintf_s(hexBuf, L"#%02X%02X%02X",
               GetRValue(g_cfg.borderColor),
               GetGValue(g_cfg.borderColor),
               GetBValue(g_cfg.borderColor));

    f << L"# LinWin - Portable Linux Window Behavior for Windows\n"
      << L"alt_drag=" << (g_cfg.altDrag ? 1 : 0) << L"\n"
      << L"focus_follows_mouse=" << (g_cfg.focusFollowsMouse ? 1 : 0) << L"\n"
      << L"ffm_auto_raise=" << (g_cfg.ffmAutoRaise ? 1 : 0) << L"\n"
      << L"ffm_delay_ms=" << g_cfg.ffmDelayMs << L"\n"
      << L"cursor_monitor_spawn=" << (g_cfg.cursorMonitorSpawn ? 1 : 0) << L"\n"
      << L"auto_tiling=" << (g_cfg.autoTiling ? 1 : 0) << L"\n"
      << L"active_border=" << (g_cfg.activeBorder ? 1 : 0) << L"\n"
      << L"border_color=" << hexBuf << L"\n"
      << L"gap_inner=" << g_cfg.gapInner << L"\n"
      << L"gap_outer=" << g_cfg.gapOuter << L"\n"
      << L"master_ratio=" << g_cfg.masterRatio << L"\n"
      << L"ignore_processes=";
    bool first = true;
    for (const auto& p : g_cfg.ignoreProcesses) {
        if (!first) f << L",";
        f << p;
        first = false;
    }
    f << L"\n";
}

// Low-level mouse hook: ultra-fast, posts work to g_msgWnd
LRESULT CALLBACK MouseHookProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode == HC_ACTION && g_cfg.enabled && g_cfg.altDrag) {
        const auto* ms = reinterpret_cast<const MSLLHOOKSTRUCT*>(lParam);
        int curMode = g_dragMode.load(std::memory_order_relaxed);

        if (curMode != 0) {
            if (wParam == WM_MOUSEMOVE) {
                g_dragCurX.store(ms->pt.x, std::memory_order_relaxed);
                g_dragCurY.store(ms->pt.y, std::memory_order_relaxed);
                if (!g_dragMovePending.exchange(true, std::memory_order_acq_rel)) {
                    PostMessageW(g_msgWnd, WM_APP_DRAG_MOVE, 0, 0);
                }
            } else if ((curMode == static_cast<int>(DragMode::Move) && wParam == WM_LBUTTONUP) ||
                       (curMode == static_cast<int>(DragMode::Resize) && wParam == WM_RBUTTONUP)) {
                g_dragMode.store(0, std::memory_order_relaxed);
                PostMessageW(g_msgWnd, WM_APP_DRAG_END, 0, 0);
                return 1; // Swallow button-up to suppress context menu
            }
        } else {
            bool altDown = (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
            if (altDown && (wParam == WM_LBUTTONDOWN || wParam == WM_RBUTTONDOWN || wParam == WM_MBUTTONDOWN)) {
                HWND hit = WindowFromPoint(ms->pt);
                HWND root = hit ? GetAncestor(hit, GA_ROOT) : nullptr;
                if (IsDraggableWindow(root)) {
                    if (wParam == WM_MBUTTONDOWN) {
                        PostMessageW(g_msgWnd, WM_APP_LOWER_WIN, reinterpret_cast<WPARAM>(root), 0);
                        return 1;
                    }
                    DragMode m = (wParam == WM_LBUTTONDOWN) ? DragMode::Move : DragMode::Resize;
                    g_dragHwnd = root;
                    g_dragStartPt = ms->pt;
                    g_dragCurX.store(ms->pt.x, std::memory_order_relaxed);
                    g_dragCurY.store(ms->pt.y, std::memory_order_relaxed);
                    g_dragMode.store(static_cast<int>(m), std::memory_order_relaxed);
                    PostMessageW(g_msgWnd, WM_APP_DRAG_START, static_cast<WPARAM>(m), 0);
                    return 1; // Swallow click
                }
            }
        }
    }
    return CallNextHookEx(g_mouseHook, nCode, wParam, lParam);
}

void CALLBACK WinEventProc(HWINEVENTHOOK, DWORD event, HWND hwnd,
                           LONG idObject, LONG idChild, DWORD, DWORD) {
    if (!g_cfg.enabled || !hwnd || idObject != OBJID_WINDOW || idChild != CHILDID_SELF) return;

    if (event == EVENT_SYSTEM_FOREGROUND) {
        UpdateActiveBorder(hwnd);
        return;
    }

    if (event == EVENT_OBJECT_SHOW) {
        if (g_seenWindows.find(hwnd) == g_seenWindows.end() && IsTileableWindow(hwnd)) {
            g_seenWindows.insert(hwnd);
            g_pendingNewWindows.insert(hwnd);
            SetTimer(g_msgWnd, TIMER_NEWWIN, 65, nullptr);
        }
        return;
    }

    if (event == EVENT_OBJECT_DESTROY) {
        bool wasSeen = g_seenWindows.erase(hwnd) > 0;
        g_pendingNewWindows.erase(hwnd);
        g_floatingWindows.erase(hwnd);
        g_borderedWindows.erase(hwnd);
        g_pinnedWindows.erase(hwnd);
        if (g_lastBorderedFg == hwnd) g_lastBorderedFg = nullptr;
        if (wasSeen && g_cfg.autoTiling) ScheduleRetile(90);
        return;
    }

    if (event == EVENT_SYSTEM_MINIMIZESTART || event == EVENT_SYSTEM_MINIMIZEEND) {
        if (g_cfg.autoTiling) ScheduleRetile(80);
    }
}

void HandleDragStart(DragMode mode) {
    if (!g_dragHwnd || !IsWindow(g_dragHwnd)) {
        g_dragMode.store(0);
        return;
    }
    CancelAltMenuActivation();
    SetForegroundWindow(g_dragHwnd);

    if (mode == DragMode::Move && IsZoomed(g_dragHwnd)) {
        RECT maxRect{};
        GetWindowRect(g_dragHwnd, &maxRect);
        double rx = (maxRect.right > maxRect.left)
                        ? static_cast<double>(g_dragStartPt.x - maxRect.left) / (maxRect.right - maxRect.left)
                        : 0.5;
        ShowWindow(g_dragHwnd, SW_RESTORE);
        RECT r{};
        GetWindowRect(g_dragHwnd, &r);
        int w = r.right - r.left;
        int h = r.bottom - r.top;
        int nx = g_dragStartPt.x - static_cast<int>(w * rx);
        int ny = std::max(0, static_cast<int>(g_dragStartPt.y) - 18);
        SetWindowPos(g_dragHwnd, nullptr, nx, ny, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
    }

    GetWindowRect(g_dragHwnd, &g_dragStartRect);

    if (mode == DragMode::Resize) {
        if (IsZoomed(g_dragHwnd)) {
            ShowWindow(g_dragHwnd, SW_RESTORE);
            GetWindowRect(g_dragHwnd, &g_dragStartRect);
        }
        int w = std::max(1, static_cast<int>(g_dragStartRect.right - g_dragStartRect.left));
        int h = std::max(1, static_cast<int>(g_dragStartRect.bottom - g_dragStartRect.top));
        double relX = static_cast<double>(g_dragStartPt.x - g_dragStartRect.left) / w;
        double relY = static_cast<double>(g_dragStartPt.y - g_dragStartRect.top) / h;

        g_resizeEdgeX = (relX < 0.33) ? -1 : (relX > 0.67 ? 1 : 0);
        g_resizeEdgeY = (relY < 0.33) ? -1 : (relY > 0.67 ? 1 : 0);
        if (g_resizeEdgeX == 0 && g_resizeEdgeY == 0) {
            g_resizeEdgeX = 1;
            g_resizeEdgeY = 1;
        }
    }
}

void HandleDragMove() {
    g_dragMovePending.store(false, std::memory_order_release);
    int mode = g_dragMode.load(std::memory_order_relaxed);
    if (mode == 0 || !g_dragHwnd || !IsWindow(g_dragHwnd)) return;

    int dx = g_dragCurX.load(std::memory_order_relaxed) - g_dragStartPt.x;
    int dy = g_dragCurY.load(std::memory_order_relaxed) - g_dragStartPt.y;

    if (mode == static_cast<int>(DragMode::Move)) {
        int nx = g_dragStartRect.left + dx;
        int ny = g_dragStartRect.top + dy;
        SetWindowPos(g_dragHwnd, nullptr, nx, ny, 0, 0,
                     SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
    } else if (mode == static_cast<int>(DragMode::Resize)) {
        int l = g_dragStartRect.left;
        int t = g_dragStartRect.top;
        int r = g_dragStartRect.right;
        int b = g_dragStartRect.bottom;
        constexpr int kMinW = 240;
        constexpr int kMinH = 160;

        if (g_resizeEdgeX < 0) l = std::min(r - kMinW, l + dx);
        else if (g_resizeEdgeX > 0) r = std::max(l + kMinW, r + dx);

        if (g_resizeEdgeY < 0) t = std::min(b - kMinH, t + dy);
        else if (g_resizeEdgeY > 0) b = std::max(t + kMinH, b + dy);

        SetWindowPos(g_dragHwnd, nullptr, l, t, r - l, b - t,
                     SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
    }
}

void RegisterHotkeys(HWND hwnd) {
    UINT mod = MOD_ALT | MOD_SHIFT | MOD_NOREPEAT;
    RegisterHotKey(hwnd, HK_CLOSE,        mod, 'Q');
    RegisterHotKey(hwnd, HK_TOGGLE_TILE,  mod, 'T');
    RegisterHotKey(hwnd, HK_TOGGLE_FLOAT, mod, VK_SPACE);
    RegisterHotKey(hwnd, HK_TOGGLE_PIN,   mod, 'P');
    RegisterHotKey(hwnd, HK_TOGGLE_MAX,   mod, 'F');
    RegisterHotKey(hwnd, HK_MAKE_MASTER,  mod, VK_RETURN);
    RegisterHotKey(hwnd, HK_RATIO_DEC,    mod, 'H');
    RegisterHotKey(hwnd, HK_RATIO_INC,    mod, 'L');
    RegisterHotKey(hwnd, HK_RETILE,       mod, 'R');
}

void UnregisterHotkeys(HWND hwnd) {
    for (int id = HK_CLOSE; id <= HK_RETILE; ++id) {
        UnregisterHotKey(hwnd, id);
    }
}

void HandleHotkey(int id) {
    if (!g_cfg.enabled && id != HK_TOGGLE_TILE) return;
    HWND fg = GetForegroundWindow();

    switch (id) {
    case HK_CLOSE:
        if (IsDraggableWindow(fg)) PostMessageW(fg, WM_CLOSE, 0, 0);
        break;
    case HK_TOGGLE_TILE:
        g_cfg.autoTiling = !g_cfg.autoTiling;
        SaveConfig();
        if (g_cfg.autoTiling) TileAllMonitors();
        break;
    case HK_TOGGLE_FLOAT:
        if (IsDraggableWindow(fg)) {
            if (g_floatingWindows.count(fg)) g_floatingWindows.erase(fg);
            else g_floatingWindows.insert(fg);
            if (g_cfg.autoTiling) TileMonitor(MonitorFromWindow(fg, MONITOR_DEFAULTTONEAREST));
        }
        break;
    case HK_TOGGLE_PIN:
        if (IsDraggableWindow(fg)) {
            LONG_PTR ex = GetWindowLongPtrW(fg, GWL_EXSTYLE);
            bool top = (ex & WS_EX_TOPMOST) != 0;
            SetWindowPos(fg, top ? HWND_NOTOPMOST : HWND_TOPMOST, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            if (top) g_pinnedWindows.erase(fg);
            else g_pinnedWindows.insert(fg);
        }
        break;
    case HK_TOGGLE_MAX:
        if (IsDraggableWindow(fg)) {
            ShowWindow(fg, IsZoomed(fg) ? SW_RESTORE : SW_MAXIMIZE);
        }
        break;
    case HK_MAKE_MASTER:
        if (g_cfg.autoTiling && IsTileableWindow(fg)) {
            g_floatingWindows.erase(fg);
            HMONITOR mon = MonitorFromWindow(fg, MONITOR_DEFAULTTONEAREST);
            g_masterPerMonitor[mon] = fg;
            TileMonitor(mon);
        }
        break;
    case HK_RATIO_DEC:
        if (g_cfg.autoTiling) {
            g_cfg.masterRatio = std::max(0.25, g_cfg.masterRatio - 0.05);
            SaveConfig();
            TileAllMonitors();
        }
        break;
    case HK_RATIO_INC:
        if (g_cfg.autoTiling) {
            g_cfg.masterRatio = std::min(0.75, g_cfg.masterRatio + 0.05);
            SaveConfig();
            TileAllMonitors();
        }
        break;
    case HK_RETILE:
        TileAllMonitors();
        break;
    }
}

HICON CreateTrayIcon() {
    constexpr int S = 32;
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = S;
    bi.bmiHeader.biHeight = -S;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    uint32_t* pixels = nullptr;
    HDC hdc = GetDC(nullptr);
    HBITMAP hColor = CreateDIBSection(hdc, &bi, DIB_RGB_COLORS, reinterpret_cast<void**>(&pixels), nullptr, 0);
    ReleaseDC(nullptr, hdc);
    if (!hColor || !pixels) return LoadIconW(nullptr, IDI_APPLICATION);

    const uint32_t bg     = 0xFF1E1E2E; // Catppuccin Base
    const uint32_t accent = 0xFF89B4FA; // Catppuccin Blue (BGRA: 0xAARRGGBB in little-endian DIB)
    const uint32_t pane2  = 0xFFA6E3A1; // Catppuccin Green

    auto put = [&](int x, int y, uint32_t c) {
        if (x >= 0 && x < S && y >= 0 && y < S) pixels[y * S + x] = c;
    };

    for (int y = 0; y < S; ++y) {
        for (int x = 0; x < S; ++x) {
            bool corner = (x < 3 && y < 3) || (x >= S - 3 && y < 3) ||
                          (x < 3 && y >= S - 3) || (x >= S - 3 && y >= S - 3);
            put(x, y, corner ? 0x00000000 : bg);
        }
    }
    // Left master pane
    for (int y = 5; y < 27; ++y)
        for (int x = 5; x < 16; ++x)
            put(x, y, accent);
    // Top-right stack pane
    for (int y = 5; y < 15; ++y)
        for (int x = 18; x < 27; ++x)
            put(x, y, pane2);
    // Bottom-right stack pane
    for (int y = 17; y < 27; ++y)
        for (int x = 18; x < 27; ++x)
            put(x, y, accent);

    HBITMAP hMask = CreateBitmap(S, S, 1, 1, nullptr);
    ICONINFO ii{};
    ii.fIcon = TRUE;
    ii.hbmColor = hColor;
    ii.hbmMask = hMask;
    HICON icon = CreateIconIndirect(&ii);
    DeleteObject(hColor);
    DeleteObject(hMask);
    return icon ? icon : LoadIconW(nullptr, IDI_APPLICATION);
}

void ShowTrayMenu(HWND hwnd) {
    HMENU menu = CreatePopupMenu();
    if (!menu) return;

    auto addToggle = [&](UINT id, const wchar_t* text, bool checked) {
        AppendMenuW(menu, MF_STRING | (checked ? MF_CHECKED : MF_UNCHECKED), id, text);
    };

    addToggle(IDM_PAUSE, L"Active (Enabled)", g_cfg.enabled);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    addToggle(IDM_TILING,     L"Auto-Tiling: Master-Stack (Alt+Shift+T)", g_cfg.autoTiling);
    addToggle(IDM_FFM,        L"Focus Follows Mouse (Sloppy Focus)", g_cfg.focusFollowsMouse);
    addToggle(IDM_FFM_RAISE,  L"  Auto-Raise on Hover", g_cfg.ffmAutoRaise);
    addToggle(IDM_ALT_DRAG,   L"Alt + Drag Move / Resize / Lower", g_cfg.altDrag);
    addToggle(IDM_CURSOR_MON, L"Open New Windows on Cursor Monitor", g_cfg.cursorMonitorSpawn);
    addToggle(IDM_BORDER,     L"Active Window Accent Border (Win11)", g_cfg.activeBorder);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, IDM_RETILE_NOW, L"Retile Now (Alt+Shift+R)");
    AppendMenuW(menu, MF_STRING, IDM_OPEN_CFG,   L"Edit linwin.ini");
    AppendMenuW(menu, MF_STRING, IDM_RELOAD_CFG, L"Reload linwin.ini");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, IDM_EXIT, L"Exit LinWin");

    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN, pt.x, pt.y, 0, hwnd, nullptr);
    PostMessageW(hwnd, WM_NULL, 0, 0);
    DestroyMenu(menu);
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_APP_TRAY:
        if (lp == WM_RBUTTONUP || lp == WM_CONTEXTMENU) {
            ShowTrayMenu(hwnd);
        } else if (lp == WM_LBUTTONDBLCLK) {
            g_cfg.autoTiling = !g_cfg.autoTiling;
            SaveConfig();
            if (g_cfg.autoTiling) TileAllMonitors();
        }
        return 0;

    case WM_APP_DRAG_START:
        HandleDragStart(static_cast<DragMode>(wp));
        return 0;

    case WM_APP_DRAG_MOVE:
        HandleDragMove();
        return 0;

    case WM_APP_DRAG_END:
        g_dragHwnd = nullptr;
        return 0;

    case WM_APP_LOWER_WIN: {
        HWND target = reinterpret_cast<HWND>(wp);
        if (IsDraggableWindow(target)) {
            CancelAltMenuActivation();
            SetWindowPos(target, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        }
        return 0;
    }

    case WM_HOTKEY:
        HandleHotkey(static_cast<int>(wp));
        return 0;

    case WM_TIMER:
        if (wp == TIMER_RETILE) {
            KillTimer(hwnd, TIMER_RETILE);
            TileAllMonitors();
        } else if (wp == TIMER_NEWWIN) {
            KillTimer(hwnd, TIMER_NEWWIN);
            std::set<HWND> batch;
            batch.swap(g_pendingNewWindows);
            bool needTile = false;
            for (HWND w : batch) {
                if (!IsTileableWindow(w)) continue;
                if (g_cfg.cursorMonitorSpawn) MoveWindowToCursorMonitor(w);
                if (g_cfg.autoTiling) needTile = true;
            }
            if (needTile) TileAllMonitors();
        }
        return 0;

    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case IDM_PAUSE:
            g_cfg.enabled = !g_cfg.enabled;
            ApplyFocusFollowsMouse();
            UpdateActiveBorder(GetForegroundWindow());
            break;
        case IDM_TILING:
            g_cfg.autoTiling = !g_cfg.autoTiling;
            SaveConfig();
            if (g_cfg.autoTiling) TileAllMonitors();
            break;
        case IDM_FFM:
            g_cfg.focusFollowsMouse = !g_cfg.focusFollowsMouse;
            SaveConfig();
            ApplyFocusFollowsMouse();
            break;
        case IDM_FFM_RAISE:
            g_cfg.ffmAutoRaise = !g_cfg.ffmAutoRaise;
            SaveConfig();
            ApplyFocusFollowsMouse();
            break;
        case IDM_ALT_DRAG:
            g_cfg.altDrag = !g_cfg.altDrag;
            SaveConfig();
            break;
        case IDM_CURSOR_MON:
            g_cfg.cursorMonitorSpawn = !g_cfg.cursorMonitorSpawn;
            SaveConfig();
            break;
        case IDM_BORDER:
            g_cfg.activeBorder = !g_cfg.activeBorder;
            SaveConfig();
            UpdateActiveBorder(GetForegroundWindow());
            break;
        case IDM_RETILE_NOW:
            TileAllMonitors();
            break;
        case IDM_OPEN_CFG:
            ShellExecuteW(nullptr, L"open", g_cfgPath.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            break;
        case IDM_RELOAD_CFG:
            LoadConfig();
            ApplyFocusFollowsMouse();
            UpdateActiveBorder(GetForegroundWindow());
            if (g_cfg.autoTiling) TileAllMonitors();
            break;
        case IDM_EXIT:
            PostQuitMessage(0);
            break;
        }
        return 0;

    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void SeedExistingWindows() {
    EnumWindows([](HWND hwnd, LPARAM) -> BOOL {
        if (IsTileableWindow(hwnd)) g_seenWindows.insert(hwnd);
        return TRUE;
    }, 0);
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int) {
    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\LinWin_Portable_Instance");
    if (!mutex || GetLastError() == ERROR_ALREADY_EXISTS) {
        if (mutex) CloseHandle(mutex);
        return 0;
    }

    // Per-monitor DPI awareness v2 (safe dynamic lookup)
    if (HMODULE u32 = GetModuleHandleW(L"user32.dll")) {
        using SetDpiFn = BOOL(WINAPI*)(HANDLE);
        if (auto fn = reinterpret_cast<SetDpiFn>(GetProcAddress(u32, "SetProcessDpiAwarenessContext"))) {
            fn(reinterpret_cast<HANDLE>(static_cast<INT_PTR>(-4)));
        }
    }

    LoadConfig();

    WNDCLASSW wc{};
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hInst;
    wc.lpszClassName = L"LinWinHiddenWindow";
    RegisterClassW(&wc);

    g_msgWnd = CreateWindowExW(0, wc.lpszClassName, L"LinWin", 0,
                               0, 0, 0, 0, HWND_MESSAGE, nullptr, hInst, nullptr);
    if (!g_msgWnd) {
        CloseHandle(mutex);
        return 1;
    }

    g_trayIcon = CreateTrayIcon();
    g_nid.cbSize = sizeof(NOTIFYICONDATAW);
    g_nid.hWnd = g_msgWnd;
    g_nid.uID = 1;
    g_nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    g_nid.uCallbackMessage = WM_APP_TRAY;
    g_nid.hIcon = g_trayIcon;
    wcscpy_s(g_nid.szTip, L"LinWin — Linux Window Behavior (Right-click for menu)");
    Shell_NotifyIconW(NIM_ADD, &g_nid);

    SeedExistingWindows();
    ApplyFocusFollowsMouse();
    RegisterHotkeys(g_msgWnd);
    UpdateActiveBorder(GetForegroundWindow());

    g_mouseHook = SetWindowsHookExW(WH_MOUSE_LL, MouseHookProc, hInst, 0);
    g_evShow    = SetWinEventHook(EVENT_OBJECT_SHOW, EVENT_OBJECT_SHOW, nullptr, WinEventProc, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    g_evDestroy = SetWinEventHook(EVENT_OBJECT_DESTROY, EVENT_OBJECT_DESTROY, nullptr, WinEventProc, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    g_evFg      = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, WinEventProc, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    g_evMin     = SetWinEventHook(EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND, nullptr, WinEventProc, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);

    if (g_cfg.autoTiling) TileAllMonitors();

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    // Clean teardown: restore everything
    if (g_mouseHook) UnhookWindowsHookEx(g_mouseHook);
    if (g_evShow)    UnhookWinEvent(g_evShow);
    if (g_evDestroy) UnhookWinEvent(g_evDestroy);
    if (g_evFg)      UnhookWinEvent(g_evFg);
    if (g_evMin)     UnhookWinEvent(g_evMin);
    UnregisterHotkeys(g_msgWnd);
    RestoreFocusFollowsMouse();
    ResetAllBorders();

    for (HWND h : g_pinnedWindows) {
        if (IsWindow(h)) {
            SetWindowPos(h, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        }
    }

    Shell_NotifyIconW(NIM_DELETE, &g_nid);
    if (g_trayIcon) DestroyIcon(g_trayIcon);
    DestroyWindow(g_msgWnd);
    CloseHandle(mutex);
    return 0;
}
