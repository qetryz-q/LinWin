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
#include <cstring>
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
#ifndef DWMWA_WINDOW_CORNER_PREFERENCE
#define DWMWA_WINDOW_CORNER_PREFERENCE 33
#endif
#ifndef DWMWA_BORDER_COLOR
#define DWMWA_BORDER_COLOR 34
#endif
#ifndef DWMWA_COLOR_DEFAULT
#define DWMWA_COLOR_DEFAULT 0xFFFFFFFFu
#endif
#ifndef PW_RENDERFULLCONTENT
#define PW_RENDERFULLCONTENT 0x00000002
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
constexpr UINT_PTR TIMER_WOBBLE   = 3;

constexpr int kWobblePad = 200;

enum MenuId : UINT {
    IDM_PAUSE = 1001,
    IDM_TILING,
    IDM_FFM,
    IDM_FFM_RAISE,
    IDM_ALT_DRAG,
    IDM_WOBBLE,
    IDM_CURSOR_MON,
    IDM_BORDER,
    IDM_CORNER_DEFAULT,
    IDM_CORNER_ROUND,
    IDM_CORNER_SMALL,
    IDM_CORNER_SHARP,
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
    bool wobbleDrag = true;
    bool focusFollowsMouse = true;
    bool ffmAutoRaise = false;
    DWORD ffmDelayMs = 90;
    bool cursorMonitorSpawn = true;
    bool autoTiling = false;
    bool activeBorder = true;
    int cornerStyle = 2; // 0=default, 1=sharp, 2=round, 3=round_small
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

struct WobbleState {
    bool active = false;
    bool settling = false;
    bool fromNativeDrag = false;
    HWND targetHwnd = nullptr;
    HWND overlayHwnd = nullptr;
    bool origHadLayered = false;
    int srcW = 0;
    int srcH = 0;
    int ovW = 0;
    int ovH = 0;
    std::vector<uint32_t> srcPixels;
    HBITMAP ovBitmap = nullptr;
    uint32_t* ovPixels = nullptr;
    HDC ovDC = nullptr;
    HGDIOBJ ovOldBmp = nullptr;

    float headX = 0.0f;
    float headY = 0.0f;
    float tailX = 0.0f;
    float tailY = 0.0f;
    float velX = 0.0f;
    float velY = 0.0f;
    float grabRelY = 0.15f;
    ULONGLONG lastTick = 0;
    ULONGLONG releaseTick = 0;
};

Config g_cfg;
WobbleState g_wobble;
HINSTANCE g_hInst = nullptr;
HWND g_msgWnd = nullptr;
HICON g_trayIcon = nullptr;
NOTIFYICONDATAW g_nid{};
HHOOK g_mouseHook = nullptr;
HWINEVENTHOOK g_evShow = nullptr;
HWINEVENTHOOK g_evDestroy = nullptr;
HWINEVENTHOOK g_evFg = nullptr;
HWINEVENTHOOK g_evMin = nullptr;
HWINEVENTHOOK g_evMoveSize = nullptr;
HWINEVENTHOOK g_evLocChange = nullptr;

BOOL g_origFfmTracking = FALSE;
BOOL g_origFfmZOrder = FALSE;
DWORD g_origFfmTimeout = 0;
bool g_savedFfmOrig = false;

std::atomic<int> g_dragMode{0};
std::atomic<int> g_dragCurX{0};
std::atomic<int> g_dragCurY{0};
std::atomic<bool> g_dragMovePending{false};
HWND g_dragHwnd = nullptr;
POINT g_dragStartPt{};
RECT g_dragStartRect{};
int g_resizeEdgeX = 0;
int g_resizeEdgeY = 0;

// Native title-bar / border drag tracking
HWND g_nativeHwnd = nullptr;
RECT g_nativeStartRect{};
bool g_nativeResized = false;
bool g_isTilingNow = false;
ULONGLONG g_lastLiveTileTick = 0;

std::set<HWND> g_seenWindows;
std::set<HWND> g_pendingNewWindows;
std::set<HWND> g_floatingWindows;
std::set<HWND> g_borderedWindows;
std::set<HWND> g_roundedWindows;
std::set<HWND> g_rgnWindows;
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
        L"TaskSwitcherWnd", L"TaskSwitcherOverlayWnd", L"LinWinWobbleOverlay"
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
    if (!hwnd || hwnd == g_msgWnd || hwnd == g_wobble.overlayHwnd) return false;
    if (!IsWindow(hwnd) || !IsWindowVisible(hwnd)) return false;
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
    if (!(style & WS_THICKFRAME) && !(style & WS_MAXIMIZEBOX)) return false;

    std::wstring cls = GetClassNameStr(hwnd);
    if (cls == L"#32770") return false;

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

void ApplyCornerStyleToWindow(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return;
    DWORD pref = (g_cfg.enabled && !IsFullscreenWindow(hwnd))
                     ? static_cast<DWORD>(std::clamp(g_cfg.cornerStyle, 0, 3))
                     : 0u;

    // 1) Try native Windows 11 DWM rounded corners
    HRESULT hr = DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &pref, sizeof(pref));
    if (SUCCEEDED(hr)) {
        if (pref == 0u) g_roundedWindows.erase(hwnd);
        else g_roundedWindows.insert(hwnd);
        return;
    }

    // 2) Fallback for Windows 10 via SetWindowRgn
    if (!g_cfg.enabled || pref == 0u || pref == 1u || IsZoomed(hwnd) || IsFullscreenWindow(hwnd)) {
        if (g_rgnWindows.erase(hwnd) > 0) {
            SetWindowRgn(hwnd, nullptr, TRUE);
        }
        return;
    }

    RECT wr{};
    if (!GetWindowRect(hwnd, &wr)) return;
    int w = wr.right - wr.left;
    int h = wr.bottom - wr.top;
    if (w < 80 || h < 60) return;

    int pL, pT, pR, pB;
    GetDwmBorderPadding(hwnd, pL, pT, pR, pB);
    pL = std::clamp(pL, 0, w / 4);
    pT = std::clamp(pT, 0, h / 4);
    pR = std::clamp(pR, 0, w / 4);
    pB = std::clamp(pB, 0, h / 4);

    int dia = (pref == 3u) ? 14 : 24; // 7px or 12px corner radius
    HRGN rgn = CreateRoundRectRgn(pL, pT, w - pR + 1, h - pB + 1, dia, dia);
    if (rgn) {
        if (SetWindowRgn(hwnd, rgn, TRUE) != 0) {
            g_rgnWindows.insert(hwnd);
        } else {
            DeleteObject(rgn);
        }
    }
}

void ApplyCornerStyleAll() {
    EnumWindows([](HWND hwnd, LPARAM) -> BOOL {
        if (IsDraggableWindow(hwnd)) ApplyCornerStyleToWindow(hwnd);
        return TRUE;
    }, 0);
}

void ResetAllCorners() {
    for (HWND h : g_roundedWindows) {
        if (IsWindow(h)) {
            DWORD def = 0;
            DwmSetWindowAttribute(h, DWMWA_WINDOW_CORNER_PREFERENCE, &def, sizeof(def));
        }
    }
    g_roundedWindows.clear();
    for (HWND h : g_rgnWindows) {
        if (IsWindow(h)) SetWindowRgn(h, nullptr, TRUE);
    }
    g_rgnWindows.clear();
}

void ApplyBorderColor(HWND hwnd, COLORREF color) {
    if (!hwnd || !IsWindow(hwnd)) return;
    if (SUCCEEDED(DwmSetWindowAttribute(hwnd, DWMWA_BORDER_COLOR, &color, sizeof(color)))) {
        if (color == DWMWA_COLOR_DEFAULT) g_borderedWindows.erase(hwnd);
        else g_borderedWindows.insert(hwnd);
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
    inputs[0].ki.wVk = 0xE8;
    inputs[1].type = INPUT_KEYBOARD;
    inputs[1].ki.wVk = 0xE8;
    inputs[1].ki.dwFlags = KEYEVENTF_KEYUP;
    SendInput(2, inputs, sizeof(INPUT));
}

// ---------- Wobble Overlay Engine ----------

void RenderWobbleFrame() {
    if (!g_wobble.active || !g_wobble.ovPixels || !g_wobble.overlayHwnd) return;

    const int srcW = g_wobble.srcW;
    const int srcH = g_wobble.srcH;
    const int ovW = g_wobble.ovW;
    const int ovH = g_wobble.ovH;

    std::memset(g_wobble.ovPixels, 0, static_cast<size_t>(ovW) * ovH * sizeof(uint32_t));

    // Soft-saturated spring lag via tanh: never hits a hard wall -> never flattens bottom!
    float rawLagX = g_wobble.tailX - g_wobble.headX;
    float rawLagY = g_wobble.tailY - g_wobble.headY;
    float lagX = std::tanh(rawLagX / 150.0f) * static_cast<float>(kWobblePad - 24);
    float lagY = std::tanh(rawLagY / 110.0f) * 55.0f;

    float stretchY = 1.0f + std::clamp(lagY / static_cast<float>(std::max(srcH, 240)), -0.08f, 0.08f);
    int drawH = std::clamp(static_cast<int>(std::round(srcH * stretchY)), 1, ovH - 2);
    int startY = std::clamp(kWobblePad + static_cast<int>(std::round(lagY * 0.25f)), 0, ovH - drawH);

    for (int iy = 0; iy < drawH; ++iy) {
        int srcY = std::clamp(static_cast<int>((static_cast<int64_t>(iy) * srcH) / drawH), 0, srcH - 1);
        float v = (static_cast<float>(srcY) / static_cast<float>(srcH)) - g_wobble.grabRelY;
        // Max |v| <= 1.0, max coefficient = 0.70 + 0.30 = 1.00 -> guaranteed within kWobblePad
        float bend = lagX * (v * std::fabs(v) * 0.70f + v * 0.30f);
        int dstX = std::clamp(kWobblePad + static_cast<int>(std::round(bend)), 0, ovW - srcW);
        std::memcpy(g_wobble.ovPixels + static_cast<size_t>(startY + iy) * ovW + dstX,
                    g_wobble.srcPixels.data() + static_cast<size_t>(srcY) * srcW,
                    static_cast<size_t>(srcW) * sizeof(uint32_t));
    }

    HDC screenDC = GetDC(nullptr);
    POINT ptSrc{0, 0};
    POINT ptDst{static_cast<int>(std::round(g_wobble.headX)) - kWobblePad,
                static_cast<int>(std::round(g_wobble.headY)) - kWobblePad};
    SIZE sz{ovW, ovH};
    BLENDFUNCTION bf{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    UpdateLayeredWindow(g_wobble.overlayHwnd, screenDC, &ptDst, &sz, g_wobble.ovDC, &ptSrc, 0, &bf, ULW_ALPHA);
    ReleaseDC(nullptr, screenDC);
}

void FinishWobble() {
    if (!g_wobble.active) return;
    KillTimer(g_msgWnd, TIMER_WOBBLE);

    HWND target = g_wobble.targetHwnd;
    if (target && IsWindow(target)) {
        if (!g_wobble.fromNativeDrag) {
            SetWindowPos(target, nullptr,
                         static_cast<int>(std::round(g_wobble.headX)),
                         static_cast<int>(std::round(g_wobble.headY)),
                         0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
        if (g_wobble.origHadLayered) {
            SetLayeredWindowAttributes(target, 0, 255, LWA_ALPHA);
        } else {
            LONG_PTR ex = GetWindowLongPtrW(target, GWL_EXSTYLE);
            SetWindowLongPtrW(target, GWL_EXSTYLE, ex & ~WS_EX_LAYERED);
            RedrawWindow(target, nullptr, nullptr, RDW_ERASE | RDW_INVALIDATE | RDW_FRAME | RDW_ALLCHILDREN);
        }
    }

    if (g_wobble.overlayHwnd) {
        ShowWindow(g_wobble.overlayHwnd, SW_HIDE);
        DestroyWindow(g_wobble.overlayHwnd);
        g_wobble.overlayHwnd = nullptr;
    }
    if (g_wobble.ovDC) {
        if (g_wobble.ovOldBmp) SelectObject(g_wobble.ovDC, g_wobble.ovOldBmp);
        DeleteDC(g_wobble.ovDC);
        g_wobble.ovDC = nullptr;
        g_wobble.ovOldBmp = nullptr;
    }
    if (g_wobble.ovBitmap) {
        DeleteObject(g_wobble.ovBitmap);
        g_wobble.ovBitmap = nullptr;
        g_wobble.ovPixels = nullptr;
    }
    g_wobble.srcPixels.clear();
    g_wobble.targetHwnd = nullptr;
    g_wobble.active = false;
    g_wobble.settling = false;
    g_wobble.fromNativeDrag = false;
}

bool StartWobble(HWND hwnd, const RECT& wr, POINT grabPt, bool fromNative) {
    FinishWobble();
    if (!g_cfg.wobbleDrag || IsZoomed(hwnd) || IsFullscreenWindow(hwnd)) return false;

    int w = wr.right - wr.left;
    int h = wr.bottom - wr.top;
    if (w < 60 || h < 60 || w > 3840 || h > 2400) return false;

    HDC screenDC = GetDC(nullptr);
    HDC capDC = CreateCompatibleDC(screenDC);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    uint32_t* capBits = nullptr;
    HBITMAP capBmp = CreateDIBSection(screenDC, &bi, DIB_RGB_COLORS, reinterpret_cast<void**>(&capBits), nullptr, 0);
    if (!capBmp || !capBits) {
        if (capBmp) DeleteObject(capBmp);
        DeleteDC(capDC);
        ReleaseDC(nullptr, screenDC);
        return false;
    }
    HGDIOBJ oldCap = SelectObject(capDC, capBmp);
    BOOL ok = PrintWindow(hwnd, capDC, PW_RENDERFULLCONTENT);
    if (!ok) ok = PrintWindow(hwnd, capDC, 0);

    bool nonZero = false;
    if (ok) {
        size_t total = static_cast<size_t>(w) * h;
        for (size_t i = 0; i < total; i += 37) {
            if ((capBits[i] & 0x00FFFFFFu) != 0) { nonZero = true; break; }
        }
    }

    if (!ok || !nonZero) {
        SelectObject(capDC, oldCap);
        DeleteObject(capBmp);
        DeleteDC(capDC);
        ReleaseDC(nullptr, screenDC);
        return false;
    }

    g_wobble.srcW = w;
    g_wobble.srcH = h;
    g_wobble.srcPixels.resize(static_cast<size_t>(w) * h);
    std::memcpy(g_wobble.srcPixels.data(), capBits, static_cast<size_t>(w) * h * sizeof(uint32_t));

    SelectObject(capDC, oldCap);
    DeleteObject(capBmp);
    DeleteDC(capDC);

    int pL, pT, pR, pB;
    GetDwmBorderPadding(hwnd, pL, pT, pR, pB);
    pL = std::clamp(pL, 0, w / 4);
    pT = std::clamp(pT, 0, h / 4);
    pR = std::clamp(pR, 0, w / 4);
    pB = std::clamp(pB, 0, h / 4);
    int rad = (g_cfg.cornerStyle == 1) ? 0 : (g_cfg.cornerStyle == 3 ? 6 : (g_cfg.cornerStyle == 2 ? 11 : 0));

    for (int y = 0; y < h; ++y) {
        uint32_t* row = g_wobble.srcPixels.data() + static_cast<size_t>(y) * w;
        bool inY = (y >= pT && y < h - pB);
        for (int x = 0; x < w; ++x) {
            if (!inY || x < pL || x >= w - pR) {
                row[x] = 0;
                continue;
            }
            if (rad > 0) {
                int lx = x - pL;
                int rx = (w - pR - 1) - x;
                int ty = y - pT;
                int by = (h - pB - 1) - y;
                int cx = std::min(lx, rx);
                int cy = std::min(ty, by);
                if (cx < rad && cy < rad) {
                    int dx = rad - cx;
                    int dy = rad - cy;
                    if (dx * dx + dy * dy > rad * rad) {
                        row[x] = 0;
                        continue;
                    }
                }
            }
            row[x] |= 0xFF000000u;
        }
    }

    int ovW = w + 2 * kWobblePad;
    int ovH = h + 2 * kWobblePad;
    g_wobble.ovW = ovW;
    g_wobble.ovH = ovH;

    BITMAPINFO ovBi{};
    ovBi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    ovBi.bmiHeader.biWidth = ovW;
    ovBi.bmiHeader.biHeight = -ovH;
    ovBi.bmiHeader.biPlanes = 1;
    ovBi.bmiHeader.biBitCount = 32;
    ovBi.bmiHeader.biCompression = BI_RGB;

    g_wobble.ovDC = CreateCompatibleDC(screenDC);
    g_wobble.ovBitmap = CreateDIBSection(screenDC, &ovBi, DIB_RGB_COLORS,
                                         reinterpret_cast<void**>(&g_wobble.ovPixels), nullptr, 0);
    ReleaseDC(nullptr, screenDC);

    if (!g_wobble.ovDC || !g_wobble.ovBitmap || !g_wobble.ovPixels) {
        FinishWobble();
        return false;
    }
    g_wobble.ovOldBmp = SelectObject(g_wobble.ovDC, g_wobble.ovBitmap);

    g_wobble.overlayHwnd = CreateWindowExW(
        WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        L"LinWinWobbleOverlay", L"", WS_POPUP,
        wr.left - kWobblePad, wr.top - kWobblePad, ovW, ovH,
        nullptr, nullptr, g_hInst, nullptr);
    if (!g_wobble.overlayHwnd) {
        FinishWobble();
        return false;
    }

    LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    g_wobble.origHadLayered = (ex & WS_EX_LAYERED) != 0;
    if (!g_wobble.origHadLayered) {
        SetWindowLongPtrW(hwnd, GWL_EXSTYLE, ex | WS_EX_LAYERED);
    }
    SetLayeredWindowAttributes(hwnd, 0, 0, LWA_ALPHA);

    g_wobble.targetHwnd = hwnd;
    g_wobble.fromNativeDrag = fromNative;
    g_wobble.headX = static_cast<float>(wr.left);
    g_wobble.headY = static_cast<float>(wr.top);
    g_wobble.tailX = g_wobble.headX;
    g_wobble.tailY = g_wobble.headY;
    g_wobble.velX = 0.0f;
    g_wobble.velY = 0.0f;
    g_wobble.grabRelY = std::clamp(static_cast<float>(grabPt.y - wr.top) / static_cast<float>(h), 0.05f, 0.95f);
    g_wobble.lastTick = GetTickCount64();
    g_wobble.active = true;
    g_wobble.settling = false;

    ShowWindow(g_wobble.overlayHwnd, SW_SHOWNOACTIVATE);
    RenderWobbleFrame();
    SetTimer(g_msgWnd, TIMER_WOBBLE, 12, nullptr);
    return true;
}

void StepWobblePhysics() {
    if (!g_wobble.active) return;
    ULONGLONG now = GetTickCount64();
    float dt = static_cast<float>(now - g_wobble.lastTick) / 1000.0f;
    g_wobble.lastTick = now;
    dt = std::clamp(dt, 0.001f, 0.030f);

    constexpr float kStiff = 260.0f;
    constexpr float kDamp  = 14.0f;

    float ax = kStiff * (g_wobble.headX - g_wobble.tailX) - kDamp * g_wobble.velX;
    float ay = kStiff * (g_wobble.headY - g_wobble.tailY) - kDamp * g_wobble.velY;
    g_wobble.velX += ax * dt;
    g_wobble.velY += ay * dt;
    g_wobble.tailX += g_wobble.velX * dt;
    g_wobble.tailY += g_wobble.velY * dt;

    RenderWobbleFrame();

    if (g_wobble.settling) {
        float dist = std::fabs(g_wobble.headX - g_wobble.tailX) + std::fabs(g_wobble.headY - g_wobble.tailY);
        float spd  = std::fabs(g_wobble.velX) + std::fabs(g_wobble.velY);
        if ((dist < 0.8f && spd < 8.0f) || (now - g_wobble.releaseTick > 650)) {
            FinishWobble();
        }
    }
}

// ---------- Placement & Live Auto-Tiling ----------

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

std::vector<HWND> CollectTiledWindows(HMONITOR mon) {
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

    if (!ctx.wins.empty()) {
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
    }
    return ctx.wins;
}

void TileMonitor(HMONITOR mon, HWND skipHwnd = nullptr) {
    if (!g_cfg.enabled || !g_cfg.autoTiling || !mon) return;
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) return;

    std::vector<HWND> wins = CollectTiledWindows(mon);
    if (wins.empty()) return;

    int outer = g_cfg.gapOuter;
    int inner = g_cfg.gapInner;
    int wx = mi.rcWork.left + outer;
    int wy = mi.rcWork.top + outer;
    int ww = (mi.rcWork.right - mi.rcWork.left) - 2 * outer;
    int wh = (mi.rcWork.bottom - mi.rcWork.top) - 2 * outer;
    if (ww < 200 || wh < 200) return;

    g_isTilingNow = true;
    auto placeWin = [&](HWND hwnd, int x, int y, int w, int h) {
        if (hwnd == skipHwnd) return;
        if (IsZoomed(hwnd)) ShowWindow(hwnd, SW_RESTORE);
        int pL, pT, pR, pB;
        GetDwmBorderPadding(hwnd, pL, pT, pR, pB);
        SetWindowPos(hwnd, nullptr, x - pL, y - pT, w + pL + pR, h + pT + pB,
                     SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
        ApplyCornerStyleToWindow(hwnd);
    };

    size_t n = wins.size();
    if (n == 1) {
        placeWin(wins[0], wx, wy, ww, wh);
        g_isTilingNow = false;
        return;
    }

    int masterW = static_cast<int>(std::round((ww - inner) * g_cfg.masterRatio));
    int stackX = wx + masterW + inner;
    int stackW = ww - masterW - inner;

    placeWin(wins[0], wx, wy, masterW, wh);

    size_t stackCount = n - 1;
    int totalInner = inner * static_cast<int>(stackCount - 1);
    int itemH = (wh - totalInner) / static_cast<int>(stackCount);
    int curY = wy;
    for (size_t i = 1; i < n; ++i) {
        int h = (i == n - 1) ? (wy + wh - curY) : itemH;
        placeWin(wins[i], stackX, curY, stackW, h);
        curY += h + inner;
    }
    g_isTilingNow = false;
}

// Updates masterRatio in real time when user resizes a tiled window
void LiveRetileFromResizedWindow(HWND resizedHwnd) {
    if (!g_cfg.enabled || !g_cfg.autoTiling || g_isTilingNow) return;
    if (!IsTileableWindow(resizedHwnd) || g_floatingWindows.count(resizedHwnd)) return;

    ULONGLONG now = GetTickCount64();
    if (now - g_lastLiveTileTick < 16) return;
    g_lastLiveTileTick = now;

    HMONITOR mon = MonitorFromWindow(resizedHwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(mon, &mi)) return;

    std::vector<HWND> wins = CollectTiledWindows(mon);
    if (wins.size() < 2) return;

    int outer = g_cfg.gapOuter;
    int inner = g_cfg.gapInner;
    int wx = mi.rcWork.left + outer;
    int ww = (mi.rcWork.right - mi.rcWork.left) - 2 * outer;
    if (ww - inner < 200) return;

    RECT wr{};
    if (!GetWindowRect(resizedHwnd, &wr)) return;
    int pL, pT, pR, pB;
    GetDwmBorderPadding(resizedHwnd, pL, pT, pR, pB);
    int visL = wr.left + pL;
    int visR = wr.right - pR;

    double newRatio = g_cfg.masterRatio;
    if (wins[0] == resizedHwnd) {
        int newMasterW = visR - visL;
        newRatio = static_cast<double>(newMasterW) / static_cast<double>(ww - inner);
    } else {
        int newMasterW = visL - wx - inner;
        newRatio = static_cast<double>(newMasterW) / static_cast<double>(ww - inner);
    }
    newRatio = std::clamp(newRatio, 0.20, 0.80);
    if (std::fabs(newRatio - g_cfg.masterRatio) > 0.002) {
        g_cfg.masterRatio = newRatio;
        TileMonitor(mon, resizedHwnd);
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

std::wstring CornerStyleToStr(int s) {
    switch (s) {
    case 1: return L"sharp";
    case 2: return L"round";
    case 3: return L"round_small";
    default: return L"default";
    }
}

int ParseCornerStyle(const std::wstring& s) {
    std::wstring l = ToLower(Trim(s));
    if (l == L"sharp" || l == L"1") return 1;
    if (l == L"round" || l == L"2") return 2;
    if (l == L"round_small" || l == L"small" || l == L"3") return 3;
    return 0;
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
      << L"wobble_drag=" << (g_cfg.wobbleDrag ? 1 : 0) << L"\n"
      << L"focus_follows_mouse=" << (g_cfg.focusFollowsMouse ? 1 : 0) << L"\n"
      << L"ffm_auto_raise=" << (g_cfg.ffmAutoRaise ? 1 : 0) << L"\n"
      << L"ffm_delay_ms=" << g_cfg.ffmDelayMs << L"\n"
      << L"cursor_monitor_spawn=" << (g_cfg.cursorMonitorSpawn ? 1 : 0) << L"\n"
      << L"auto_tiling=" << (g_cfg.autoTiling ? 1 : 0) << L"\n"
      << L"active_border=" << (g_cfg.activeBorder ? 1 : 0) << L"\n"
      << L"border_color=" << hexBuf << L"\n"
      << L"corner_style=" << CornerStyleToStr(g_cfg.cornerStyle) << L"\n"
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

void LoadConfig() {
    g_cfgPath = GetExeDir() + L"\\linwin.ini";
    std::wifstream f(g_cfgPath);
    if (!f) {
        SaveConfig();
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
            else if (k == L"wobble_drag") g_cfg.wobbleDrag = asBool(v);
            else if (k == L"focus_follows_mouse") g_cfg.focusFollowsMouse = asBool(v);
            else if (k == L"ffm_auto_raise") g_cfg.ffmAutoRaise = asBool(v);
            else if (k == L"ffm_delay_ms") g_cfg.ffmDelayMs = static_cast<DWORD>(std::clamp(std::stoi(v), 0, 2000));
            else if (k == L"cursor_monitor_spawn") g_cfg.cursorMonitorSpawn = asBool(v);
            else if (k == L"auto_tiling") g_cfg.autoTiling = asBool(v);
            else if (k == L"active_border") g_cfg.activeBorder = asBool(v);
            else if (k == L"border_color") g_cfg.borderColor = ParseHexColor(v, g_cfg.borderColor);
            else if (k == L"corner_style") g_cfg.cornerStyle = ParseCornerStyle(v);
            else if (k == L"gap_inner") g_cfg.gapInner = std::clamp(std::stoi(v), 0, 64);
            else if (k == L"gap_outer") g_cfg.gapOuter = std::clamp(std::stoi(v), 0, 64);
            else if (k == L"master_ratio") g_cfg.masterRatio = std::clamp(std::stod(v), 0.20, 0.80);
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
                return 1;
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
                    return 1;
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
        if (IsDraggableWindow(hwnd)) ApplyCornerStyleToWindow(hwnd);
        return;
    }

    if (event == EVENT_SYSTEM_MOVESIZESTART) {
        if (g_dragMode.load(std::memory_order_relaxed) == 0 && IsDraggableWindow(hwnd)) {
            g_nativeHwnd = hwnd;
            g_nativeResized = false;
            GetWindowRect(hwnd, &g_nativeStartRect);
        }
        return;
    }

    if (event == EVENT_OBJECT_LOCATIONCHANGE) {
        if (g_isTilingNow) return;
        if (hwnd == g_nativeHwnd && g_dragMode.load(std::memory_order_relaxed) == 0) {
            RECT wr{};
            if (!GetWindowRect(hwnd, &wr)) return;
            int oldW = g_nativeStartRect.right - g_nativeStartRect.left;
            int oldH = g_nativeStartRect.bottom - g_nativeStartRect.top;
            int newW = wr.right - wr.left;
            int newH = wr.bottom - wr.top;

            if (newW != oldW || newH != oldH) {
                g_nativeResized = true;
                if (g_wobble.active && g_wobble.targetHwnd == hwnd) FinishWobble();
                ApplyCornerStyleToWindow(hwnd);
                LiveRetileFromResizedWindow(hwnd);
            } else if (wr.left != g_nativeStartRect.left || wr.top != g_nativeStartRect.top) {
                if (g_cfg.wobbleDrag) {
                    if (!g_wobble.active) {
                        POINT pt{};
                        GetCursorPos(&pt);
                        StartWobble(hwnd, g_nativeStartRect, pt, true);
                    }
                    if (g_wobble.active && g_wobble.targetHwnd == hwnd) {
                        g_wobble.headX = static_cast<float>(wr.left);
                        g_wobble.headY = static_cast<float>(wr.top);
                    }
                }
            }
        }
        return;
    }

    if (event == EVENT_SYSTEM_MOVESIZEEND) {
        if (hwnd == g_nativeHwnd) {
            bool wasResized = g_nativeResized;
            g_nativeHwnd = nullptr;
            g_nativeResized = false;

            if (g_wobble.active && g_wobble.targetHwnd == hwnd) {
                RECT wr{};
                if (GetWindowRect(hwnd, &wr)) {
                    g_wobble.headX = static_cast<float>(wr.left);
                    g_wobble.headY = static_cast<float>(wr.top);
                }
                g_wobble.settling = true;
                g_wobble.releaseTick = GetTickCount64();
            }
            ApplyCornerStyleToWindow(hwnd);
            if (wasResized && g_cfg.autoTiling) {
                SaveConfig();
                TileMonitor(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST));
            }
        }
        return;
    }

    if (event == EVENT_OBJECT_SHOW) {
        if (IsDraggableWindow(hwnd)) ApplyCornerStyleToWindow(hwnd);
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
        g_roundedWindows.erase(hwnd);
        g_rgnWindows.erase(hwnd);
        g_pinnedWindows.erase(hwnd);
        if (g_lastBorderedFg == hwnd) g_lastBorderedFg = nullptr;
        if (g_nativeHwnd == hwnd) g_nativeHwnd = nullptr;
        if (g_wobble.active && g_wobble.targetHwnd == hwnd) FinishWobble();
        if (wasSeen && g_cfg.autoTiling) ScheduleRetile(90);
        return;
    }

    if (event == EVENT_SYSTEM_MINIMIZESTART || event == EVENT_SYSTEM_MINIMIZEEND) {
        if (g_cfg.autoTiling) ScheduleRetile(80);
    }
}

void HandleDragStart(DragMode mode) {
    FinishWobble();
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

    if (mode == DragMode::Move && g_cfg.wobbleDrag) {
        StartWobble(g_dragHwnd, g_dragStartRect, g_dragStartPt, false);
    } else if (mode == DragMode::Resize) {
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
        if (g_wobble.active) {
            g_wobble.headX = static_cast<float>(nx);
            g_wobble.headY = static_cast<float>(ny);
        } else {
            SetWindowPos(g_dragHwnd, nullptr, nx, ny, 0, 0,
                         SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
        }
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
        ApplyCornerStyleToWindow(g_dragHwnd);
        LiveRetileFromResizedWindow(g_dragHwnd);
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
    for (int id = HK_CLOSE; id <= HK_RETILE; ++id) UnregisterHotKey(hwnd, id);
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
            ApplyCornerStyleToWindow(fg);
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
            g_cfg.masterRatio = std::max(0.20, g_cfg.masterRatio - 0.05);
            SaveConfig();
            TileAllMonitors();
        }
        break;
    case HK_RATIO_INC:
        if (g_cfg.autoTiling) {
            g_cfg.masterRatio = std::min(0.80, g_cfg.masterRatio + 0.05);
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

    const uint32_t bg     = 0xFF1E1E2E;
    const uint32_t accent = 0xFF89B4FA;
    const uint32_t pane2  = 0xFFA6E3A1;

    auto put = [&](int x, int y, uint32_t c) {
        if (x >= 0 && x < S && y >= 0 && y < S) pixels[y * S + x] = c;
    };

    for (int y = 0; y < S; ++y)
        for (int x = 0; x < S; ++x) {
            bool corner = (x < 3 && y < 3) || (x >= S - 3 && y < 3) ||
                          (x < 3 && y >= S - 3) || (x >= S - 3 && y >= S - 3);
            put(x, y, corner ? 0x00000000 : bg);
        }
    for (int y = 5; y < 27; ++y)
        for (int x = 5; x < 16; ++x) put(x, y, accent);
    for (int y = 5; y < 15; ++y)
        for (int x = 18; x < 27; ++x) put(x, y, pane2);
    for (int y = 17; y < 27; ++y)
        for (int x = 18; x < 27; ++x) put(x, y, accent);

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

    auto addToggle = [&](HMENU m, UINT id, const wchar_t* text, bool checked) {
        AppendMenuW(m, MF_STRING | (checked ? MF_CHECKED : MF_UNCHECKED), id, text);
    };

    addToggle(menu, IDM_PAUSE, L"Active (Enabled)", g_cfg.enabled);
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    addToggle(menu, IDM_TILING,     L"Auto-Tiling: Master-Stack (Alt+Shift+T)", g_cfg.autoTiling);
    addToggle(menu, IDM_FFM,        L"Focus Follows Mouse (Sloppy Focus)", g_cfg.focusFollowsMouse);
    addToggle(menu, IDM_FFM_RAISE,  L"  Auto-Raise on Hover", g_cfg.ffmAutoRaise);
    addToggle(menu, IDM_ALT_DRAG,   L"Alt + Drag Move / Resize / Lower", g_cfg.altDrag);
    addToggle(menu, IDM_WOBBLE,     L"Wobble (Jelly) Effect on Window Drag", g_cfg.wobbleDrag);
    addToggle(menu, IDM_CURSOR_MON, L"Open New Windows on Cursor Monitor", g_cfg.cursorMonitorSpawn);
    addToggle(menu, IDM_BORDER,     L"Active Window Accent Border (Win11)", g_cfg.activeBorder);

    HMENU cornerMenu = CreatePopupMenu();
    addToggle(cornerMenu, IDM_CORNER_ROUND,   L"Round (Win10 + Win11)", g_cfg.cornerStyle == 2);
    addToggle(cornerMenu, IDM_CORNER_SMALL,   L"Round Small",           g_cfg.cornerStyle == 3);
    addToggle(cornerMenu, IDM_CORNER_SHARP,   L"Sharp (i3 / Hyprland)", g_cfg.cornerStyle == 1);
    addToggle(cornerMenu, IDM_CORNER_DEFAULT, L"System Default",        g_cfg.cornerStyle == 0);
    AppendMenuW(menu, MF_POPUP, reinterpret_cast<UINT_PTR>(cornerMenu), L"Window Corners");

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

    case WM_APP_DRAG_END: {
        HWND finished = g_dragHwnd;
        g_dragHwnd = nullptr;
        if (g_wobble.active) {
            g_wobble.settling = true;
            g_wobble.releaseTick = GetTickCount64();
        } else if (finished && IsWindow(finished)) {
            ApplyCornerStyleToWindow(finished);
            if (g_cfg.autoTiling) {
                SaveConfig();
                TileMonitor(MonitorFromWindow(finished, MONITOR_DEFAULTTONEAREST));
            }
        }
        return 0;
    }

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
        if (wp == TIMER_WOBBLE) {
            StepWobblePhysics();
        } else if (wp == TIMER_RETILE) {
            KillTimer(hwnd, TIMER_RETILE);
            TileAllMonitors();
        } else if (wp == TIMER_NEWWIN) {
            KillTimer(hwnd, TIMER_NEWWIN);
            std::set<HWND> batch;
            batch.swap(g_pendingNewWindows);
            bool needTile = false;
            for (HWND w : batch) {
                if (!IsTileableWindow(w)) continue;
                ApplyCornerStyleToWindow(w);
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
            ApplyCornerStyleAll();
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
        case IDM_WOBBLE:
            g_cfg.wobbleDrag = !g_cfg.wobbleDrag;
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
        case IDM_CORNER_DEFAULT:
            g_cfg.cornerStyle = 0; SaveConfig(); ApplyCornerStyleAll(); break;
        case IDM_CORNER_SHARP:
            g_cfg.cornerStyle = 1; SaveConfig(); ApplyCornerStyleAll(); break;
        case IDM_CORNER_ROUND:
            g_cfg.cornerStyle = 2; SaveConfig(); ApplyCornerStyleAll(); break;
        case IDM_CORNER_SMALL:
            g_cfg.cornerStyle = 3; SaveConfig(); ApplyCornerStyleAll(); break;
        case IDM_RETILE_NOW:
            TileAllMonitors();
            break;
        case IDM_OPEN_CFG:
            ShellExecuteW(nullptr, L"open", g_cfgPath.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            break;
        case IDM_RELOAD_CFG:
            LoadConfig();
            ApplyFocusFollowsMouse();
            ApplyCornerStyleAll();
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
        if (IsDraggableWindow(hwnd)) ApplyCornerStyleToWindow(hwnd);
        if (IsTileableWindow(hwnd)) g_seenWindows.insert(hwnd);
        return TRUE;
    }, 0);
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR, int) {
    g_hInst = hInst;
    HANDLE mutex = CreateMutexW(nullptr, TRUE, L"Local\\LinWin_Portable_Instance");
    if (!mutex || GetLastError() == ERROR_ALREADY_EXISTS) {
        if (mutex) CloseHandle(mutex);
        return 0;
    }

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

    WNDCLASSW owc{};
    owc.lpfnWndProc = DefWindowProcW;
    owc.hInstance = hInst;
    owc.lpszClassName = L"LinWinWobbleOverlay";
    RegisterClassW(&owc);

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

    g_mouseHook  = SetWindowsHookExW(WH_MOUSE_LL, MouseHookProc, hInst, 0);
    g_evShow     = SetWinEventHook(EVENT_OBJECT_SHOW, EVENT_OBJECT_SHOW, nullptr, WinEventProc, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    g_evDestroy  = SetWinEventHook(EVENT_OBJECT_DESTROY, EVENT_OBJECT_DESTROY, nullptr, WinEventProc, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    g_evFg       = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, WinEventProc, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    g_evMin      = SetWinEventHook(EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND, nullptr, WinEventProc, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    g_evMoveSize = SetWinEventHook(EVENT_SYSTEM_MOVESIZESTART, EVENT_SYSTEM_MOVESIZEEND, nullptr, WinEventProc, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    g_evLocChange= SetWinEventHook(EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE, nullptr, WinEventProc, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);

    if (g_cfg.autoTiling) TileAllMonitors();

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    FinishWobble();
    if (g_mouseHook)   UnhookWindowsHookEx(g_mouseHook);
    if (g_evShow)      UnhookWinEvent(g_evShow);
    if (g_evDestroy)   UnhookWinEvent(g_evDestroy);
    if (g_evFg)        UnhookWinEvent(g_evFg);
    if (g_evMin)       UnhookWinEvent(g_evMin);
    if (g_evMoveSize)  UnhookWinEvent(g_evMoveSize);
    if (g_evLocChange) UnhookWinEvent(g_evLocChange);
    UnregisterHotkeys(g_msgWnd);
    RestoreFocusFollowsMouse();
    ResetAllBorders();
    ResetAllCorners();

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
