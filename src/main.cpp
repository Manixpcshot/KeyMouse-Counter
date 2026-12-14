#include "app.h"
#include "icon_app.h"
#include <wtypes.h>
#include <gdiplus.h>
#include <shellapi.h>
#include <dwmapi.h>
#include <objbase.h>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <algorithm>

using namespace Gdiplus;

#define WM_TRAY (WM_APP + 1)
#define TIMER_ID 1
#ifndef LLKHF_REPEAT
#define LLKHF_REPEAT 0x100
#endif

static HHOOK g_hKb = nullptr, g_hMouse = nullptr;
static POINT g_lastPt{0, 0};
static bool g_havePt = false;
static HICON g_icon = nullptr;
static NOTIFYICONDATAW g_nid{};
static bool g_fastTimer = false;
static std::chrono::steady_clock::time_point g_lastTick;
static std::chrono::steady_clock::time_point g_lastSave;
static std::chrono::steady_clock::time_point g_lastPaint;
static float g_paintCostMs = 16.0f; // smoothed UiPaint duration (ms)

static void UpdateTimerSpeed(bool fast) {
    if (fast == g_fastTimer) return;
    g_fastTimer = fast;
    SetTimer(g_hwnd, TIMER_ID, fast ? 16 : 1000, nullptr);
}

static void ShowMainWindow() {
    bool wasHidden = !IsWindowVisible(g_hwnd);
    ShowWindow(g_hwnd, SW_SHOW);
    SetForegroundWindow(g_hwnd);
    if (wasHidden) UiOnShow();
    UpdateTimerSpeed(true);
    InvalidateRect(g_hwnd, nullptr, FALSE);
}

static void HideMainWindow() {
    ShowWindow(g_hwnd, SW_HIDE);
    UpdateTimerSpeed(g_settings.overlayEnabled || g_settings.hudEnabled);
}

// ================= hooks =================
// The low-level hooks run on a dedicated thread with its own message pump.
// They only enqueue tiny events; the main thread drains the queue on its
// timer. System-wide mouse/keyboard input therefore stays responsive even
// while the UI is busy painting (this was the source of the input lag).
enum HookEvType : unsigned char {
    EV_KEYDOWN = 0, // ovk, flags bit0 = count this press (not auto-repeat)
    EV_KEYUP   = 1, // ovk
    EV_CLICK   = 2, // id, x, y (screen coords)
    EV_BTNUP   = 3, // ovk (VK_LBUTTON / VK_RBUTTON)
    EV_WHEEL   = 4, // n
};
struct HookEv {
    unsigned char type;
    unsigned char flags;
    short ovk;
    int id;
    int x, y;
    long long n;
};
static CRITICAL_SECTION g_evCs;
static std::vector<HookEv> g_evQueue;
static volatile LONG64 g_pendingDist = 0;
static HANDLE g_hookThread = nullptr;
static DWORD g_hookThreadId = 0;

static void PushEv(const HookEv& ev) {
    EnterCriticalSection(&g_evCs);
    if (g_evQueue.size() < 8192) g_evQueue.push_back(ev); // drop under extreme flood
    LeaveCriticalSection(&g_evCs);
}

// Merge everything the hook thread recorded into the session stats.
// Must run on the main thread (it touches UI/tracker state).
static void DrainHookEvents() {
    std::vector<HookEv> local;
    EnterCriticalSection(&g_evCs);
    local.swap(g_evQueue);
    LeaveCriticalSection(&g_evCs);

    long long dist = (long long)InterlockedExchange64(&g_pendingDist, 0);
    if (dist > 0) {
        g_session.distance += dist;
        g_totals.distance += dist;
        g_dirty = true;
        UiNotifyActivity(ACT_MOVE, 0);
    }

    for (const HookEv& ev : local) {
        switch (ev.type) {
            case EV_KEYDOWN: {
                OverlayKeyEvent(ev.ovk, true);
                if (!(ev.flags & 1)) { // ignore auto-repeat for counting
                    g_session.keys++; g_session.perKey[ev.ovk]++;
                    g_totals.keys++; g_totals.perKey[ev.ovk]++;
                    g_dirty = true;
                    TrackerOnKey(ev.ovk);
                    UiNotifyActivity(ACT_KEY, ev.ovk);
                }
                break;
            }
            case EV_KEYUP:
                OverlayKeyEvent(ev.ovk, false);
                break;
            case EV_CLICK: {
                int id = ev.id;
                g_session.clicks++; g_session.perMouse[id]++;
                g_totals.clicks++; g_totals.perMouse[id]++;
                g_dirty = true;
                POINT pt{ev.x, ev.y};
                TrackerOnClick(id, pt);
                UiNotifyActivity(ACT_CLICK, id);
                // light the overlay mouse buttons (and LMB/RMB keycaps)
                static const int ovBtn[6] = {0, VK_LBUTTON, VK_RBUTTON, VK_MBUTTON,
                                            VK_XBUTTON1, VK_XBUTTON2};
                if (id >= 1 && id <= 5) OverlayKeyEvent(ovBtn[id], true);
                break;
            }
            case EV_BTNUP:
                OverlayKeyEvent(ev.ovk, false);
                break;
            case EV_WHEEL: {
                long long n = ev.n;
                g_session.wheel += n; g_totals.wheel += n;
                g_dirty = true;
                UiNotifyActivity(ACT_WHEEL, (int)n);
                OverlayWheelPulse();
                break;
            }
        }
    }
}

static LRESULT CALLBACK KbProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode == HC_ACTION) {
        auto* k = (KBDLLHOOKSTRUCT*)lParam;
        int vk = NormVk((int)k->vkCode);
        if (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN) {
            HookEv ev{};
            ev.type = EV_KEYDOWN;
            ev.ovk = (short)vk;
            ev.flags = (k->flags & LLKHF_REPEAT) ? 1 : 0;
            PushEv(ev);
        } else if (wParam == WM_KEYUP || wParam == WM_SYSKEYUP) {
            HookEv ev{};
            ev.type = EV_KEYUP;
            ev.ovk = (short)vk;
            PushEv(ev);
        }
    }
    return CallNextHookEx(nullptr, nCode, wParam, lParam);
}

static LRESULT CALLBACK MouseProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode == HC_ACTION) {
        auto* m = (MSLLHOOKSTRUCT*)lParam;
        switch (wParam) {
            case WM_LBUTTONDOWN: {
                HookEv ev{}; ev.type = EV_CLICK; ev.id = 1; ev.x = m->pt.x; ev.y = m->pt.y;
                PushEv(ev);
                break;
            }
            case WM_LBUTTONUP: {
                HookEv ev{}; ev.type = EV_BTNUP; ev.ovk = (short)VK_LBUTTON;
                PushEv(ev);
                break;
            }
            case WM_RBUTTONDOWN: {
                HookEv ev{}; ev.type = EV_CLICK; ev.id = 2; ev.x = m->pt.x; ev.y = m->pt.y;
                PushEv(ev);
                break;
            }
            case WM_RBUTTONUP: {
                HookEv ev{}; ev.type = EV_BTNUP; ev.ovk = (short)VK_RBUTTON;
                PushEv(ev);
                break;
            }
            case WM_MBUTTONDOWN: {
                HookEv ev{}; ev.type = EV_CLICK; ev.id = 3; ev.x = m->pt.x; ev.y = m->pt.y;
                PushEv(ev);
                break;
            }
            case WM_MBUTTONUP: {
                HookEv ev{}; ev.type = EV_BTNUP; ev.ovk = (short)VK_MBUTTON;
                PushEv(ev);
                break;
            }
            case WM_XBUTTONDOWN: {
                HookEv ev{}; ev.type = EV_CLICK;
                ev.id = (m->flags & XBUTTON2) ? 5 : 4;
                ev.x = m->pt.x; ev.y = m->pt.y;
                PushEv(ev);
                break;
            }
            case WM_XBUTTONUP: {
                HookEv ev{}; ev.type = EV_BTNUP;
                ev.ovk = (short)((m->flags & XBUTTON2) ? VK_XBUTTON2 : VK_XBUTTON1);
                PushEv(ev);
                break;
            }
            case WM_MOUSEWHEEL:
            case WM_MOUSEHWHEEL: {
                long long n = llabs((long long)(short)HIWORD(m->mouseData)) / 120;
                if (n == 0) n = 1;
                HookEv ev{}; ev.type = EV_WHEEL; ev.n = n;
                PushEv(ev);
                break;
            }
            case WM_MOUSEMOVE:
                if (g_havePt) {
                    double dx = m->pt.x - g_lastPt.x, dy = m->pt.y - g_lastPt.y;
                    double dist = sqrt(dx * dx + dy * dy);
                    // A jump >1000px in a single event is a cursor warp
                    // (SetCursorPos / window snap / game camera), not real motion.
                    if (dist > 0.0 && dist <= 1000.0) {
                        long long d = (long long)(dist + 0.5);
                        if (d > 0) InterlockedAdd64(&g_pendingDist, d);
                    }
                }
                g_lastPt = m->pt; g_havePt = true;
                break;
        }
    }
    return CallNextHookEx(nullptr, nCode, wParam, lParam);
}

static DWORD WINAPI HookThreadProc(LPVOID) {
    g_hookThreadId = GetCurrentThreadId();
    g_hKb = SetWindowsHookExW(WH_KEYBOARD_LL, KbProc, g_hInst, 0);
    g_hMouse = SetWindowsHookExW(WH_MOUSE_LL, MouseProc, g_hInst, 0);
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    if (g_hKb) { UnhookWindowsHookEx(g_hKb); g_hKb = nullptr; }
    if (g_hMouse) { UnhookWindowsHookEx(g_hMouse); g_hMouse = nullptr; }
    return 0;
}

// ================= app icon =================
static HICON MakeIcon() {
    // generated artwork first: rounded gradient badge with a keyboard key
    {
        HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, kmc_app_icon_png_len);
        if (hg) {
            void* p = GlobalLock(hg);
            if (p) {
                memcpy(p, kmc_app_icon_png, kmc_app_icon_png_len);
                GlobalUnlock(hg);
            }
            IStream* stm = nullptr;
            if (SUCCEEDED(CreateStreamOnHGlobal(hg, FALSE, &stm))) {
                Bitmap* bmp = Bitmap::FromStream(stm);
                if (bmp && bmp->GetLastStatus() == Ok) {
                    HICON hi = nullptr;
                    if (SUCCEEDED(bmp->GetHICON(&hi)) && hi) {
                        // stm/hg intentionally live for the whole process
                        // (GDI+ may read from the stream later)
                        return hi;
                    }
                }
                if (bmp) delete bmp;
                stm->Release();
            }
            GlobalFree(hg);
        }
    }
    // fallback: procedurally drawn badge
    HDC screen = GetDC(nullptr);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = 32;
    bi.bmiHeader.biHeight = -32;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(nullptr, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bmp) { ReleaseDC(nullptr, screen); return nullptr; }
    memset(bits, 0, 32 * 32 * 4);
    HDC mem = CreateCompatibleDC(screen);
    HBITMAP old = (HBITMAP)SelectObject(mem, bmp);
    Graphics g(mem);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetTextRenderingHint(TextRenderingHintAntiAliasGridFit);

    GraphicsPath p;
    REAL d = 16;
    p.AddArc(RectF(1, 1, d, d), 180, 90);
    p.AddArc(RectF(31 - d, 1, d, d), 270, 90);
    p.AddArc(RectF(31 - d, 31 - d, d, d), 0, 90);
    p.AddArc(RectF(1, 31 - d, d, d), 90, 90);
    p.CloseFigure();
    LinearGradientBrush b(PointF(1, 1), PointF(31, 31), Color(255, 99, 102, 241), Color(255, 56, 189, 248));
    g.FillPath(&b, &p);

    FontFamily fam(UiFontFamilyName());
    Font f(&fam, 17, FontStyleBold);
    SolidBrush w(Color(255, 255, 255, 255));
    StringFormat sf;
    sf.SetAlignment(StringAlignmentCenter);
    sf.SetLineAlignment(StringAlignmentCenter);
    g.DrawString(L"K", -1, &f, RectF(0, 0, 32, 32), &sf, &w);

    HBITMAP mask = CreateBitmap(32, 32, 1, 0, nullptr);
    ICONINFO ii{};
    ii.fIcon = TRUE;
    ii.hbmColor = bmp;
    ii.hbmMask = mask;
    HICON h = CreateIconIndirect(&ii);
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteObject(mask);
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);
    return h;
}

// ================= tray =================
static void TrayAdd() {
    g_nid.cbSize = sizeof(g_nid);
    g_nid.hWnd = g_hwnd;
    g_nid.uID = 1;
    g_nid.uFlags = NIF_ICON | NIF_MESSAGE | NIF_TIP;
    g_nid.uCallbackMessage = WM_TRAY;
    g_nid.hIcon = g_icon;
    lstrcpynW(g_nid.szTip, L"KeyMouse Counter", 128);
    Shell_NotifyIconW(NIM_ADD, &g_nid);
}
static void TrayRemove() { Shell_NotifyIconW(NIM_DELETE, &g_nid); }

static void TrayMenu() {
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, 1, L"Open");
    AppendMenuW(m, MF_STRING | (g_settings.overlayEnabled ? MF_CHECKED : 0), 4, L"Show 2D Keyboard Overlay");
    AppendMenuW(m, MF_STRING | (g_settings.hudEnabled ? MF_CHECKED : 0), 5, L"Show Game HUD");
    AppendMenuW(m, MF_STRING, 2, L"Reset statistics");
    AppendMenuW(m, MF_STRING, 6, L"Check for updates");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, 3, L"Exit");
    POINT p;
    GetCursorPos(&p);
    SetForegroundWindow(g_hwnd);
    int id = TrackPopupMenu(m, TPM_RETURNCMD | TPM_LEFTBUTTON | TPM_RIGHTBUTTON, p.x, p.y, 0, g_hwnd, nullptr);
    DestroyMenu(m);
    if (id == 1) ShowMainWindow();
    else if (id == 2) { g_session.clear(); g_totals.clear(); TrackerReset(); g_dirty = true; SaveAll(); }
    else if (id == 3) { DestroyWindow(g_hwnd); }
    else if (id == 4) {
        g_settings.overlayEnabled = !g_settings.overlayEnabled;
        OverlaySyncSettings();
        g_dirty = true;
        SaveAll();
        UpdateTimerSpeed(IsWindowVisible(g_hwnd) || g_settings.overlayEnabled || g_settings.hudEnabled);
    } else if (id == 5) {
        g_settings.hudEnabled = !g_settings.hudEnabled;
        HudSyncSettings();
        g_dirty = true;
        SaveAll();
        UpdateTimerSpeed(IsWindowVisible(g_hwnd) || g_settings.overlayEnabled || g_settings.hudEnabled);
    } else if (id == 6) {
        UpdaterCheckNow();
    }
}

// ================= window =================
static LRESULT CALLBACK WndProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_PAINT: {
            auto t0 = std::chrono::steady_clock::now();
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(h, &ps);
            RECT rc;
            GetClientRect(h, &rc);
            UiPaint(dc, rc);
            EndPaint(h, &ps);
            auto t1 = std::chrono::steady_clock::now();
            float ms = std::chrono::duration<float, std::milli>(t1 - t0).count();
            g_paintCostMs = g_paintCostMs * 0.85f + ms * 0.15f; // adaptive frame pacing
            g_lastPaint = t1;
            return 0;
        }
        case WM_SETCURSOR: {
            if (LOWORD(lp) == HTCLIENT) {
                SetCursor(LoadCursorW(nullptr, UiIsHoveringInteractive() ? IDC_HAND : IDC_ARROW));
                return TRUE;
            }
            break;
        }
        case WM_MOUSEMOVE: {
            POINT pt{(LONG)(short)LOWORD(lp), (LONG)(short)HIWORD(lp)};
            UiMouseMove(pt, true);
            return 0;
        }
        case WM_MOUSELEAVE:
            UiMouseLeave();
            return 0;
        case WM_LBUTTONDOWN: {
            POINT pt{(LONG)(short)LOWORD(lp), (LONG)(short)HIWORD(lp)};
            SetFocus(h);
            UiMouseDown(pt);
            return 0;
        }
        case WM_LBUTTONUP: {
            POINT pt{(LONG)(short)LOWORD(lp), (LONG)(short)HIWORD(lp)};
            UiMouseUp(pt);
            return 0;
        }
        case WM_MOUSEWHEEL: {
            POINT pt{(LONG)(short)LOWORD(lp), (LONG)(short)HIWORD(lp)};
            ScreenToClient(h, &pt);
            UiMouseWheel((short)HIWORD(wp), pt);
            return 0;
        }
        case WM_TIMER: {
            auto now = std::chrono::steady_clock::now();
            float dt = std::chrono::duration<float>(now - g_lastTick).count();
            g_lastTick = now;
            dt = std::min(std::max(dt, 0.001f), 0.05f);

            DrainHookEvents();

            if (g_dirty && std::chrono::duration<float>(now - g_lastSave).count() >= 2.0f) {
                SaveAll();
                g_lastSave = now;
            }

            bool visible = IsWindowVisible(h) && !IsIconic(h);
            bool motion = false;
            if (visible) motion = UiTick(dt);
            OverlayTick(dt);
            HudTick(dt);
            TrackerTick();

            UpdateTimerSpeed(visible || g_settings.overlayEnabled || g_settings.hudEnabled);
            if (visible) {
                // Adaptive repaint pacing: full rate while something animates
                // (capped by how long a frame actually takes), and a cheap
                // ~7 fps refresh while idle so an open window barely costs CPU.
                float since = std::chrono::duration<float, std::milli>(now - g_lastPaint).count();
                float gap = motion ? std::min(std::max(g_paintCostMs * 1.5f, 16.0f), 66.0f)
                                   : 150.0f;
                if (since >= gap) InvalidateRect(h, nullptr, FALSE);
            }
            return 0;
        }
        case WM_CLOSE:
            if (g_settings.closeToTray) HideMainWindow();
            else DestroyWindow(h);
            return 0;
        case WM_DESTROY:
            TrayRemove();
            OverlayDestroy();
            HudDestroy();
            DrainHookEvents(); // flush any pending input before the final save
            SaveAll();
            PostQuitMessage(0);
            return 0;
        case WM_UPDATE_NOTIFY: {
            // a newer version exists — remember the offer so background
            // checks don't re-prompt; the custom dialog does the asking now
            std::string tag = UpdaterPendingTag(); // set by the worker before the post
            if (!wp && g_settings.updateDismissed == tag) return 0; // auto: postponed already
            g_settings.updateDismissed = tag; // handled: never re-prompt this version
            g_dirty = true;
            SaveAll();
            UpdateDialogShowPrompt();
            return 0;
        }
        case WM_UPDATE_UPTODATE:
            // only manual checks post this message — celebrate with the dialog
            UpdateDialogShowUptodate();
            return 0;
        case WM_UPDATE_FAILED:
            UpdaterOnStatus(UDS_ERROR, -1);
            if (wp) UpdateDialogShowError(); // background failures stay silent
            return 0;
        case WM_UPDATE_PROGRESS:
            UpdaterOnStatus(UDS_DOWNLOADING, (int)wp);
            UpdateDialogProgress((int)wp, (long long)lp);
            return 0;
        case WM_UPDATE_STATUS:
            UpdaterOnStatus((int)wp, (int)lp);
            return 0;
        case WM_UPDATE_READY: {
            UpdaterOnStatus(UDS_READY, -1);
            // consented flow (or an open progress dialog) = install now: spawn
            // the swap helper and leave; otherwise this was a silent background
            // prefetch — offer the "update ready" dialog instead.
            if (wp || UpdateDialogIsDownloading()) {
                UpdateDialogClose();
                if (UpdaterStartSwap()) DestroyWindow(h);
                else UpdateDialogShowError();
                return 0;
            }
            std::string tag = UpdaterPendingTag();
            if (!lp && g_settings.updateDismissed == tag) return 0; // auto: user said Later
            g_settings.updateDismissed = tag; // handled: never re-offer this version
            g_dirty = true;
            SaveAll();
            UpdateDialogShowReady();
            return 0;
        }
        case WM_ENDSESSION:
            if (wp) SaveAll();
            break;
        case WM_TRAY:
            if (lp == WM_LBUTTONDBLCLK) ShowMainWindow();
            else if (lp == WM_RBUTTONUP || lp == WM_CONTEXTMENU) TrayMenu();
            return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

// ================= entry =================
int WINAPI WinMain(HINSTANCE hi, HINSTANCE, LPSTR, int) {
    g_hInst = hi;
    g_startTime = std::chrono::steady_clock::now();
    g_lastTick = g_startTime;
    g_lastSave = g_startTime;
    g_lastPaint = g_startTime;

    HANDLE mx = CreateMutexW(nullptr, FALSE, L"KeyMouseCounter_SingleInstance");
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        MessageBoxW(nullptr, L"KeyMouse Counter is already running.", L"KeyMouse Counter", MB_ICONINFORMATION | MB_OK);
        return 0;
    }

    Gdiplus::GdiplusStartupInput gsi;
    ULONG_PTR tok = 0;
    GdiplusStartup(&tok, &gsi, nullptr);

    LoadAll();
    TrackerInit();
    g_settings.autostart = ReadAutostart();
    UiInit();

    WNDCLASSW wc{};
    wc.style = CS_DROPSHADOW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hi;
    wc.lpszClassName = L"KeyMouseCounter";
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    RegisterClassW(&wc);

    const int W = 1020, H = 700;
    int x = (GetSystemMetrics(SM_CXSCREEN) - W) / 2;
    int y = (GetSystemMetrics(SM_CYSCREEN) - H) / 2;
    g_hwnd = CreateWindowExW(0, L"KeyMouseCounter", L"KeyMouse Counter",
                             WS_POPUP | WS_CLIPCHILDREN, x, y, W, H, nullptr, nullptr, hi, nullptr);
    if (!g_hwnd) return 1;

    DWORD cornerPref = 2; // DWMWCP_ROUND
    HRESULT hr = DwmSetWindowAttribute(g_hwnd, 33, &cornerPref, sizeof(cornerPref));
    if (FAILED(hr)) {
        HRGN rgn = CreateRoundRectRgn(0, 0, W + 1, H + 1, 28, 28);
        SetWindowRgn(g_hwnd, rgn, TRUE);
    }

    g_icon = MakeIcon();
    if (g_icon) {
        SendMessageW(g_hwnd, WM_SETICON, ICON_SMALL, (LPARAM)g_icon);
        SendMessageW(g_hwnd, WM_SETICON, ICON_BIG, (LPARAM)g_icon);
    }

    OverlayInit();
    HudInit();

    InitializeCriticalSection(&g_evCs);
    g_hookThread = CreateThread(nullptr, 0, HookThreadProc, nullptr, 0, nullptr);

    TrayAdd();
    UpdaterStart(); // background: check GitHub for a newer release
    if (g_settings.startMinimized) {
        ShowWindow(g_hwnd, SW_HIDE);
        UpdateTimerSpeed(g_settings.overlayEnabled || g_settings.hudEnabled);
    } else {
        UiOnShow();
        AnimateWindow(g_hwnd, 240, AW_BLEND | AW_ACTIVATE); // soft fade-in on launch
        UpdateTimerSpeed(true);
    }

    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }

    if (g_hookThread) {
        if (g_hookThreadId) PostThreadMessageW(g_hookThreadId, WM_QUIT, 0, 0);
        if (WaitForSingleObject(g_hookThread, 3000) == WAIT_TIMEOUT) {
            if (g_hKb) UnhookWindowsHookEx(g_hKb);
            if (g_hMouse) UnhookWindowsHookEx(g_hMouse);
        }
        CloseHandle(g_hookThread);
        g_hookThread = nullptr;
    }
    DeleteCriticalSection(&g_evCs);
    SaveAll();
    GdiplusShutdown(tok);
    (void)mx;
    return 0;
}
