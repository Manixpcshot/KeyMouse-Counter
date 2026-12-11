#include "app.h"
#include <wtypes.h>
#include <gdiplus.h>
#include <shellapi.h>
#include <dwmapi.h>
#include <cmath>
#include <cstdlib>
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
static void BumpMouse(int id, POINT pt) {
    g_session.clicks++; g_session.perMouse[id]++;
    g_totals.clicks++; g_totals.perMouse[id]++;
    g_dirty = true;
    TrackerOnClick(id, pt);
    UiNotifyActivity(ACT_CLICK, id);
}

static LRESULT CALLBACK KbProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode == HC_ACTION) {
        auto* k = (KBDLLHOOKSTRUCT*)lParam;
        int vk = NormVk((int)k->vkCode);
        if (wParam == WM_KEYDOWN || wParam == WM_SYSKEYDOWN) {
            OverlayKeyEvent(vk, true);
            if (!(k->flags & LLKHF_REPEAT)) { // ignore auto-repeat for counting
                g_session.keys++; g_session.perKey[vk]++;
                g_totals.keys++; g_totals.perKey[vk]++;
                g_dirty = true;
                TrackerOnKey(vk);
                UiNotifyActivity(ACT_KEY, vk);
            }
        } else if (wParam == WM_KEYUP || wParam == WM_SYSKEYUP) {
            OverlayKeyEvent(vk, false);
        }
    }
    return CallNextHookEx(g_hKb, nCode, wParam, lParam);
}

static LRESULT CALLBACK MouseProc(int nCode, WPARAM wParam, LPARAM lParam) {
    if (nCode == HC_ACTION) {
        auto* m = (MSLLHOOKSTRUCT*)lParam;
        switch (wParam) {
            case WM_LBUTTONDOWN: BumpMouse(1, m->pt); OverlayKeyEvent(VK_LBUTTON, true); break;
            case WM_LBUTTONUP:   OverlayKeyEvent(VK_LBUTTON, false); break;
            case WM_RBUTTONDOWN: BumpMouse(2, m->pt); OverlayKeyEvent(VK_RBUTTON, true); break;
            case WM_RBUTTONUP:   OverlayKeyEvent(VK_RBUTTON, false); break;
            case WM_MBUTTONDOWN: BumpMouse(3, m->pt); break;
            case WM_XBUTTONDOWN: BumpMouse((m->flags & XBUTTON2) ? 5 : 4, m->pt); break;
            case WM_MOUSEWHEEL:
            case WM_MOUSEHWHEEL: {
                long long n = llabs((long long)(short)HIWORD(m->mouseData)) / 120;
                if (n == 0) n = 1;
                g_session.wheel += n; g_totals.wheel += n; g_dirty = true;
                UiNotifyActivity(ACT_WHEEL, (int)n);
                break;
            }
            case WM_MOUSEMOVE:
                if (g_havePt) {
                    double dx = m->pt.x - g_lastPt.x, dy = m->pt.y - g_lastPt.y;
                    long long d = (long long)sqrt(dx * dx + dy * dy);
                    if (d > 0) {
                        g_session.distance += d; g_totals.distance += d;
                        UiNotifyActivity(ACT_MOVE, 0);
                    }
                }
                g_lastPt = m->pt; g_havePt = true;
                break;
        }
    }
    return CallNextHookEx(g_hMouse, nCode, wParam, lParam);
}

// ================= app icon =================
static HICON MakeIcon() {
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

    FontFamily fam(L"Segoe UI");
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
            PAINTSTRUCT ps;
            HDC dc = BeginPaint(h, &ps);
            RECT rc;
            GetClientRect(h, &rc);
            UiPaint(dc, rc);
            EndPaint(h, &ps);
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

            if (g_dirty && std::chrono::duration<float>(now - g_lastSave).count() >= 2.0f) {
                SaveAll();
                g_lastSave = now;
            }

            bool visible = IsWindowVisible(h) && !IsIconic(h);
            if (visible) UiTick(dt);
            OverlayTick(dt);
            HudTick(dt);
            TrackerTick();

            UpdateTimerSpeed(visible || g_settings.overlayEnabled || g_settings.hudEnabled);
            if (visible) InvalidateRect(h, nullptr, FALSE);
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
            SaveAll();
            PostQuitMessage(0);
            return 0;
        case WM_UPDATE_NOTIFY: {
            // a newer version exists; ask the user exactly once per version
            static bool promptOpen = false;
            std::string tag = UpdaterPendingTag(); // set by the worker before the post
            if (promptOpen) return 0;
            if (!wp && g_settings.updateDismissed == tag) return 0; // auto: postponed already
            std::wstring tagW;
            for (char c : tag) tagW.push_back((wchar_t)(unsigned char)c);
            wchar_t text[640];
            swprintf(text, 640,
                     L"نسخه جدید KeyMouse Counter (%s) منتشر شده است.\n\n"
                     L"الان آپدیت شود؟\n"
                     L"(برنامه یک‌بار بسته می‌شود، خودکار جایگزین و دوباره بالا می‌آید)",
                     tagW.c_str());
            promptOpen = true;
            int r = MessageBoxW(h, text, L"آپدیت جدید",
                                MB_YESNO | MB_ICONINFORMATION | MB_TOPMOST | MB_SETFOREGROUND);
            promptOpen = false;
            g_settings.updateDismissed = tag; // handled or postponed: never re-prompt this version
            g_dirty = true;
            if (r == IDYES) UpdaterApplyNow();
            SaveAll();
            return 0;
        }
        case WM_UPDATE_UPTODATE:
            MessageBoxW(h, L"شما به‌روز هستید!\nآخرین نسخهٔ KeyMouse Counter نصب است.",
                        L"بررسی آپدیت",
                        MB_OK | MB_ICONINFORMATION | MB_TOPMOST | MB_SETFOREGROUND);
            return 0;
        case WM_UPDATE_FAILED:
            if (wp) {
                MessageBoxW(h,
                            L"دانلود آپدیت انجام نشد.\nاتصال اینترنت را بررسی کنید و دوباره تلاش کنید.",
                            L"خطا در آپدیت",
                            MB_OK | MB_ICONWARNING | MB_TOPMOST | MB_SETFOREGROUND);
            }
            return 0;
        case WM_UPDATE_READY:
            // the helper script waits for this process to exit, replaces the
            // exe and starts the new version — one single restart.
            DestroyWindow(h);
            return 0;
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

    g_hKb = SetWindowsHookExW(WH_KEYBOARD_LL, KbProc, hi, 0);
    g_hMouse = SetWindowsHookExW(WH_MOUSE_LL, MouseProc, hi, 0);

    TrayAdd();
    UpdaterStart(); // background: check GitHub for a newer release
    if (g_settings.startMinimized) {
        ShowWindow(g_hwnd, SW_HIDE);
        UpdateTimerSpeed(g_settings.overlayEnabled || g_settings.hudEnabled);
    } else {
        UiOnShow();
        ShowWindow(g_hwnd, SW_SHOW);
        UpdateWindow(g_hwnd);
        UpdateTimerSpeed(true);
    }

    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }

    if (g_hKb) UnhookWindowsHookEx(g_hKb);
    if (g_hMouse) UnhookWindowsHookEx(g_hMouse);
    SaveAll();
    GdiplusShutdown(tok);
    (void)mx;
    return 0;
}
